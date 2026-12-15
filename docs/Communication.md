# 通信扩展：先接状态，再决定是否传数据

框架交付的是一个可替换的 C++ 端口，不是网络客户端或卫星终端软件。开发者先从 [产品入口](../products/starter/product.cpp) 找到 `std::make_unique<comm::NoLink>()`。这个占位对象不打开设备、不发包、不模拟正常读数。默认的“不可用”意为**尚未接入**，不是诊断出断网。

## 1. 哪些代码归项目，哪些归框架

| 位置 | 负责什么 |
|---|---|
| [sdk/communication.hpp](../sdk/communication.hpp) | 不依赖 Web、SQLite 或厂商 SDK 的 C++17 端口。只定义状态、能力、收发边界和生命周期。通常无需修改 |
| [产品侧 link_port.hpp](../products/starter/link_port.hpp) | 把链路的就绪状态投影成框架可读的指标。未配置、等待样本、过期和离线分开处理 |
| 你自己的产品目录 | 新增板级适配器、协议解析与业务处理。项目决定需要读哪些指标、是否允许发送、如何判定交付成功 |
| [tests/communication_tests.cpp](../tests/communication_tests.cpp) | 纯内存的单槽测试替身，演示背压和数据报边界。不编入产品，不连接外部设备 |

普通 IP 项目可以把现有连接管理器接进来；民用卫星通信项目可以只读已授权终端软件提供的连接快照。两者都不需要为框架新增产品专有页面。没有状态来源时保留 `NoLink`；没有数据通道时只实现状态端口。**管理网页与业务链路相互独立**，打开网页不会启动业务网络。

## 2. 最小模板：只读现有快照

在自己的产品目录新建 `snapshot_link.hpp`。下面的模板只接受一个**不会阻塞、不会抛异常**的取快照函数；它不在采样线程里连接设备或等待数据。

```cpp
#pragma once
#include "sdk/communication.hpp"

namespace embfw::project_link {
class SnapshotLink final : public comm::Link {
public:
    using Read = comm::Status (*)() noexcept;
    explicit SnapshotLink(Read read) noexcept : read_(read) {}
private:
    Read read_;
    comm::Code on_open(comm::TimePoint) noexcept override {
        return read_ ? comm::Code::ok : comm::Code::not_configured;
    }
    comm::Status observe() const noexcept override {
        return read_ ? read_() : comm::Status{};
    }
    void on_close() noexcept override {}
};
}
```

在产品实现里包含这个头，把原来的 `std::make_unique<comm::NoLink>()` 换成 `std::make_unique<project_link::SnapshotLink>(&read_snapshot)`。其中 `read_snapshot` 由你提供，签名为 `embfw::comm::Status read_snapshot() noexcept`。如果来自其他线程，请在适配器内做有界、线程安全的快照交接，不能直接读取正在修改的对象。

连接尚未提供首份观察值时，可返回 `state = LinkState::connecting` 且不填时间；取到有效观察值后，填写状态和**真正采样时**的 `observed_at`。不要在每次查询时给旧数据刷新时间。默认模板仅展示在线指标，其他字段须在产品的 `ModuleSpec.metrics` 及采样回调中分别声明、映射和限定读取范围；增加一个 C++ 字段不等于已经在网页展示。

| 字段 | 含义 |
|---|---|
| `state` | `unconfigured` 未接入，`offline` 明确离线，`connecting` 建立中，`online` 在线，`degraded` 降级，`failed` 异常，`closed` 已释放 |
| `observed_at` | 本机单调时钟时间。调用 `fresh(now, max_age)` 判断时效，缺时间、未来时间、负阈值均不新鲜。有效期边界包含在内，不跨重启或跨设备比较 |
| `rx_bytes`、`tx_bytes` | 当前会话累计字节数。重连、重启或计数复位后重新建立速率基线。不要转成浮点数再传给网页 |
| `rtt_ms`、`loss_permyriad` | 毫秒、万分比（100 表示 1%）。默认不规定采样窗口或探测协议，产品应说明来源和统计区间 |
| `snr_db`、`rx_level_dbm` | 已有终端报告的信噪比与接收电平，单位分别为 dB 和 dBm。只有来源、单位、采样时刻明确时才填写 |

空的可选字段表示未知，不是 0。超过 10000 的丢失比例和非有限质量数值会被 `status()` 清为空。不同来源的更新时间不一致时，拆分观察项或使用最早的有效采样时间，避免把过期数据当作当前值。

**已关闭和未采到值是两种情况。** 调用 `close()` 后，`Link::status()` 返回 `closed`，不再向驱动取时间戳。模板把这种状态映射为 `null / unavailable / not_available`，不是暂时等待首帧的 `null / waiting / no_sample`，更不是明确离线的 `false / ok`。重新接入要建立新实例。0.3.0 派生过的项目不会自动重写：若已复制并修改 `link_port.hpp`，请对照新版 [模板](../products/starter/link_port.hpp)，将关闭判断放在时间戳检查之前。

## 3. 需要收发时才扩展

- 继承 `comm::Link`，构造时传入 `Capabilities{framing, max_send_bytes, max_receive_bytes}`。每个方向上限由产品和板级预算决定；0 表示该方向禁用。默认 `Framing::none` 两个上限均为 0。按需覆盖 `on_send` 和 `on_receive`。这些参数是**单次调用**边界，不是链路速率或内存总预算。
- 一个对象同一时刻只由一个执行上下文操作。生命周期为 `open(deadline)` → 获取快照或按需收发 → 停止使用 → `close()`。成功打开只表示适配器就绪，不等于已经在线。打开失败要能安全清理。关闭幂等，不可复开；资源仍要由派生类按 RAII 释放。需要长期 I/O 的项目应让唯一的工作线程持有具体资源，向采样端交接快照，不与采样线程或 HTTP 回调并发操作同一对象。
- `send(data, size, deadline)` 与 `receive(data, capacity, deadline)` 在返回前借用缓冲区，不能保存调用者指针。空指针、零长度和超过声明上限的调用不会进入适配器。接收容量同样不能超过声明值。此通用端口不支持零长度业务报文。
- `Framing::stream` 允许部分成功；调用者只处理 `bytes` 指明的有效长度，分帧、拼包和剩余字节由项目处理。`Framing::datagram` 一次发送应完整接受一帧，接收端不得把截断帧当作成功；若缓存中的完整帧放不下，返回 `buffer_too_small` 并保留该帧。无法提供此语义的底层需要有界适配，或不声明该能力。
- 接口不内置无界排队、重发或重连。`would_block` 表示暂不能继续，不要忙等；由产品决定稍后再试、暂停上游或丢弃并计数。所有钩子都必须遵守绝对单调截止时间，重试不得重置整笔预算。框架只能拒绝**已经过期**的调用，不能中断任意阻塞驱动。
- 成功要求 `0 < bytes <= 传入长度`；失败一律返回 0 字节。与契约不符的结果会变成 `contract_error`，不能假定操作一定没发生。发送成功只说明**本地适配器接受**，不代表对端收到。对端确认、消息身份、未知结果核对和重复处理由产品协议定义，不能盲目重发。
- 多链路为每条链路分别创建对象和稳定的实例 ID。路由、切换策略、业务报文、硬件操作及站点授权不在框架内。不要把设备密钥、完整报文或身份材料写入通用日志、配置或网页。

## 4. 先做无设备验证

在解压后的源码根目录执行：

```sh
TEST_DIR=$(mktemp -d) &&
c++ -std=c++17 -I. tests/communication_tests.cpp -o "$TEST_DIR/communication-test" &&
"$TEST_DIR/communication-test"
```

预期打印 `PASS 3 communication SDK groups (in-memory only)`。三组测试分别检查空适配器与观察时效、收发上限与生命周期、流式和数据报返回值。接入真实产品后，仍需对自己选用的 SDK、实际链路和板卡独立测试；这里没有验证公网、卫星终端、驱动或真实数据传输。
