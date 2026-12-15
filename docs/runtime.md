# 接入一个采样模块

本页讲如何把新输入端接到运行时。先运行根目录 README 里的空模板。网页不是必需项。先看命令行输出里的 `metrics` 和 `logs`，再碰真实驱动。

## 1. 从一个读数开始

建议先读 [sdk/runtime.hpp](../sdk/runtime.hpp) 和 [链路状态模块](../products/starter/link_port.hpp)。每个模块实例需要一个稳定的名字，如 `link.aux`。用完整键 `link.aux.latency_ms` 表示它的一项指标，不要用数组下标，也不要在客户端拆分显示名作为标识。项目级 `project.*` 留给配置服务。

以下函数演示一个只读输入。读数来自组合根传入的函数。它没有权限查询 SQLite、处理 HTTP 或决定监听地址。

```cpp
#include "sdk/runtime.hpp"
#include <optional>
#include <utility>

embfw::ModuleSpec latency(std::function<std::optional<double>()> read) {
    embfw::ModuleSpec s;
    s.module = "link.aux";
    s.label = "备用链路";
    s.description = "仅观察，不写设备";
    embfw::MetricDef v;
    v.id = "link.aux.latency_ms";
    v.type = "number";
    v.label = "时延";
    v.unit = "ms";
    v.precision = 2;
    v.minimum = 0;
    v.maximum = 60000;
    s.metrics.push_back(v);
    s.sample = [read = std::move(read)] {
        embfw::Reading r;
        r.id = "link.aux.latency_ms";
        if (auto n = read()) {
            r.value = *n;
        } else {
            r.quality = "unavailable";
            r.reason = "no_sample";
        }
        return std::vector<embfw::Reading>{r};
    };
    return s;
}
```

在自己的 `products/<新产品>/product.cpp` 里把该模块加入清单，例如 `p.modules.push_back(latency(read_latency_ms));`。仅在单元测试中可显式传 `[] { return std::optional<double>{3.3}; }`。实际板卡应传入按 BSP 配置绑定的驱动，不得在读取失败时替换为模拟值。

* `number` 放 `double`，`uint64` 放 `std::uint64_t`，`boolean` 放 `bool`。网页和命令行按十进制字符串发送大整数。不要把缺失读数强转成零。非 `ok` 状态清空值。首读可用 `waiting/first_sample`，计数复位用 `reset/counter_reset`，无权限用 `denied/denied`。
* 同一模块可以有多个实例。每段标识限 1 至 32 个小写英文字母、数字或下划线；多实例时同时更改模块名、指标键、配置键、绑定和采样返回的键。模块的能力 ID 是 `模块.实例.status`。采样函数须恰好为每个定义返回一项，顺序不限；越界值、缺值或错误类型不会作为正常读数发布。
* 允许的展示控件是 `number`、`status`、`progress` 和 `trend`。阈值或目标引用应加入本实例的 `config_keys`，且对应产品配置中确有启用的数值字段。进度条必须提供目标。若读数依赖配置，采样开始时一次取得不可变快照，使用其值并在每项 `Reading.config_revision` 中携带其修订号。下一轮再取新快照。
* 存在不可选的输入时，在 `probe` 检查设备身份和绑定。无错误返回空字符串，失败返回稳定原因码，例如 `denied`、`timeout`。可选实例设 `required=false`；未安装用 `not_installed`，不发布该实例。暂时故障保留不可用占位。本版探测失败后须修复并重启；已成功启动的采样源下一次正常读数可以恢复。必要实例的探测、准备或启动失败会中止启动。
* `requires_modules` 和 `optional_modules` 填完整实例 ID。启动前检查循环和硬依赖；运行时硬依赖有缺失、非正常或过期值，依赖该输入的下游数据不可用。可选依赖只约束存在时的启动顺序，不保证数据有效。

## 2. 理解启动与停止

单一生命周期所有者按 `add → start → stop` 操作。检查所有 `RuntimeError`：转换为真表示错误，`code`、`subject` 和 `hint` 用于定位。不要复用停过的运行实例。

* 按依赖顺序逐个调用 `probe → prepare → start → 首次采样`。失败时，成功启动的实例调用 `stop`，成功准备的实例调用 `release`，顺序反转。若某一步内部部分成功又报错，该步应自行释放其未交接的资源。探测不保留资源，停止和释放回调不得抛异常。
* 首次采样同步进行；随后 liblsx 的 TimerWheel 只投递工作。最多两个采样工作线程，每个实例只能排队或执行一个采样。忙时合并触发；返回超出一个周期的读数标为 `timeout` 并延后重试。默认 2 秒采样、6 秒过期；`sample_revision` 是实例自己的采样序号，和配置修订号不同。消费提示可调 `drain_hints()`，最多暂存 64 个提示。溢出时 `resync=true`，应重新读取完整快照。
* **启动成功不等于数据就绪。** 每个实例的第一批指标全部为 `ok` 时，运行时自动记录一次 `DataReady`。例如 CPU 利用率首轮要建基线：`waiting` 仍增加采样序号，但不触发就绪；后续获得有效差值且其余字段也有效时才触发。若首批有效值也标志着一次故障恢复，依次记录 `Recovered` 和 `DataReady`。之后即使发生计数复位或再次恢复，也不会为同一实例重复记录首批就绪。事件只作提示，读者仍应检查每项指标的当前质量。
* 必须从所有者线程停止，不能在定时器或采样回调里调用 `stop()`。先关管理入口，再关运行时，最后释放存储和驱动。运行时清空未开始的工作，等待定时器和在途采样退出，丢弃迟到结果，不分离仍在使用资源的线程。**这里没有抢占式中断**。驱动函数必须实现自己的有界 I/O；永久阻塞会拖住启动、工作线程或退出。传入不可控阻塞源须先设计进程隔离，不能靠一个超时数字代替。
* 各实例可能并发。组合根应确保被捕获的对象活到所有回调退出，并自行同步共享资源。跨实例读取需要驱动端声明线程安全或独立串行化；运行时不会替驱动加全局锁。

## 3. 看懂 Linux 指标

`linux_status(数据卷路径)` 提供 `system.main`。这些路径由受信的组合根固定，不接收网页路径。采样只用内核文件和系统调用，无 shell 或公网访问。

| 指标后缀 | 口径与缺失处理 |
|---|---|
| `cpu_pct` | 取 /proc/stat 总 CPU 前 8 项相邻增量，空闲为 idle + iowait，guest 不重复相加。首读等待；无增量、回绕或格式不符不报 0%。 |
| `mem_total_bytes`、`mem_available_bytes`、`mem_free_bytes` | /proc/meminfo 的对应 kB 乘 1024。缺少 MemAvailable 时单列缺失，不用 MemFree 填充。 |
| `disk_available_bytes` | 对指定数据卷调用 statvfs，使用普通用户可用块数乘片大小，不是整盘剩余或可持久性保证。 |
| `interfaces` | /proc/net/dev 可见接口数，包括回环；不代表链路已连通。 |
| `uptime_s` | Linux 模块创建后的单调秒数，非设备上电时间。 |

只给本地受信消费者使用 `RuntimeScope` 的通配权限。服务端从已验证会话生成授权范围，使用 `capability_version(scope)`，禁止将客户端提供的角色或模块列表直接作为授权。HTTP 适配器负责外层启动 ID、版本和分页；进程内快照按实例集合裁剪，不自行生成用户身份。

## 4. 日志和预算

`runtime.log("link.aux", RuntimeEvent::CounterReset)` 只允许注册且可见的模块使用受审事件模板。请勿再手工补发运行时自动产生的 `DataReady`。要增加事件，在 SDK 枚举和 [services/log.cpp](../services/log.cpp) 的映射同时添加。不要把异常正文、密钥、认证头或设备路径拼进模板。默认没有任意文本日志或持久日志出口。日志不是配置审计回执。

环形日志受记录数及保守编码体积双限制，至多 512 项、256 KiB，模板和标识在写入前限制在 1 KiB 以内。单次读取 1 至 50 条，级别可选 `info`、`warn`、`error`。序号只在模块内递增，用“启动 ID + 实例 + seq”识别记录。读取无匹配时也更新游标。游标只在原运行实例、身份、会话、授权版本及筛选范围内有效，最多保存 256 个位置，淘汰后重新读取。仅当可见且符合筛选的记录确实被覆盖时返回 `gap`，丢失总数未知。空结果不等于服务不可用，先检查 `LogPage.error`。

`RuntimeLimits` 限制注册数量、声明的模块预算和缓存容量，不能替代实际内存测量。上限为 32 个模块、128 项指标，每模块最多 16 项。默认声明预算合计 1 MiB，**不是进程内存上限**。驱动、线程栈、容器与游标开销、JSON 临时副本、TLS 和 SQLite 均需在目标板另测。首次运行可在构建目录执行 `ctest -R '^runtime$' --output-on-failure`，覆盖注册、依赖与清理、授权范围、降级、日志、慢源和 Linux 探测七组检查；不替代实物断电或长稳验收。
