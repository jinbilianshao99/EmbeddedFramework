# EmbeddedFramework 0.3.1｜从空工程到嵌入式 Linux 程序

**你将做出什么？** 从空模板生成自己的可执行文件，验证项目名和配置重启保留，写一个由配置控制的只读状态模块，再选择是否启用本机管理页。最后把同样的步骤迁移到真实板卡的编译环境。练习只用本机内存和独立临时目录，不要接终端或操作现场库。

| 你现在想做什么 | 从哪里开始 | 完成标志 |
|---|---|---|
| 第一次使用 | 第 1～3 节 | 运行自己的程序，改名后重启能读回 |
| 给项目增加功能 | 第 4～6 节 | 提示线可配置，样本与配置版本匹配，错误值不保存 |
| 查看页面、追踪一次调用 | 第 7～8 节 | 回环状态接口可用，知道该在哪个文件打断点 |
| 准备上板、维护和升级 | 第 9～11 节 | 交叉编译与依赖核对完成；实板结果单独记录 |

如单独拿到本文，先解压对应的 `EmbeddedFramework-0.3.1-source.zip`，用包内 `docs/DeveloperTutorial.md` 阅读，文内链接按该目录组织。**练习目录叫 `link_lab`，与 README 里的 `my_link` 不同。** 之前跟着 README 做过练习，也无需清理或覆盖原项目。

## 1. 先分清开发机、板卡和源文件

| 位置 | 放什么 | 不放什么 |
|---|---|---|
| Linux 开发机，如你的 Manjaro x86_64 | 源码、编译器、CMake、Make 或 Ninja、测试环境；以后加板厂 SDK | 不拿本机编译出的 x86 程序给 ARM 板运行 |
| 板卡只读程序分区 | 目标架构的可执行程序、匹配的运行库及许可说明 | 不需要安装 CMake、Python、数据库服务或 Node.js |
| 板卡独立持久目录 | 每台设备对应的清单、锁、SQLite 配置与相关文件 | 不用临时目录承诺掉电保存；不把调试证书写进配置库 |

先用普通账户打开终端，进入含 `CMakeLists.txt`、`products/`、`sdk/` 的**源码根目录**。除特别说明外，所有命令都在同一终端、这个目录中运行。不要以 root 编译或启动。检查：

```sh
pwd
ls CMakeLists.txt products/starter/product.cpp sdk/runtime.hpp
uname -m
cc --version
c++ --version
cmake --version
python3 --version
command -v make || command -v ninja
```

需要可用的 C 编译器、具备完整 C++17 支持的编译器与标准库、CMake ≥ 3.18，及 Make 或 Ninja。自动生成和本文验证脚本用 Python ≥ 3.8；可替代的手工复制见 [Starter](Starter.md)。无 Web 默认从 [vendor](../vendor/README.md) 离线构建随包的 liblsx 与 SQLite，无须上网下载它们；不是说离线电脑无需预装编译工具。若只有 Ninja，首次配置时在每条 `cmake -S` 命令末尾加 `-G Ninja`；也可在运行教程前 `export CMAKE_GENERATOR=Ninja`。已有构建目录不能直接换生成器。

**先做个判断：** 只是要使用框架，先到第 2 节。想先跑空模板的回归测试，可用以下独立目录。查看 `ctest -N` 列出的测试名，缺 Python 时可能少注册测试，不要只看“100%”。

```sh
cmake -S . -B build/check -DEMBFW_PRODUCTS=starter -DEMBFW_WEB=OFF -DBUILD_TESTING=ON
cmake --build build/check --parallel 2
(cd build/check && ctest -N && ctest --output-on-failure)
```

若使用 CLion，可打开源码根目录的 `CMakeLists.txt`，为每类目标单独建构建目录，把下文的 `-D...` 放到相应 CMake 配置里；运行参数用 `status --state 绝对路径 --device dev01` 等。终端练习也能在 IDE 内置终端完成。不要用同一数据目录同时启动 IDE 调试进程和终端进程。

## 2. 生成空工程，编出自己的程序

```sh
python3 tools/new_project.py link_lab '链路练习台'
ls products/link_lab
cmake -S . -B build/link_lab -DEMBFW_PRODUCTS=link_lab -DEMBFW_WEB=OFF -DBUILD_TESTING=OFF
cmake --build build/link_lab --parallel 2
BIN="$PWD/build/link_lab/link_lab"
"$BIN" --help
```

**结果**：生成器只新增 `products/link_lab/` 下三个文件。构建后 `--help` 输出框架版本和 `init/status/run/set/reset`。内存紧张时把并行度降到 1。重复运行生成器不会覆盖已存在的目录；继续开发只需改文件和重新构建。

| 文件 | 你应该改什么 |
|---|---|
| `products/link_lab/product.cpp` | 先看 `compose()` 的 TODO。声明产品身份、默认值、参数、模块与实例；不要在此开设备、阻塞等待或读取尚未创建的配置库。 |
| `products/link_lab/link_port.hpp` | 把自己的适配器快照投影为指标，约定缺失、过期、已知离线的区别。 |
| `products/link_lab/CMakeLists.txt` | 目标名称来自目录名。以后新增实际存在的 `.cpp`，就在本目录用 `target_sources(${product_target} PRIVATE 你的实现.cpp)` 列出。厂商库也只链接到目标产品。 |

`link_lab` 是固定产品 ID；`dev01` 是开发练习用的设备 ID；“链路练习台”是出厂显示名。**改显示名不等于改 ID**。生成器接受小写英文字母开头、小写字母/数字/下划线组成、最多 32 个字符的非保留 ID。显示名用 1～96 个 UTF-8 字节的可见文字，中文占用的是字节而不是一个字符一个字节。

本教程只改自己的工程，其余源码不要复制进产品目录。想要同时编译两款产品，可在**新的**构建目录指定 `'-DEMBFW_PRODUCTS=starter;link_lab'`，引号用来保护分号。完整目录职责见 [源码导读](SourceMap.md)。

## 3. 首次初始化、读状态、改名并重启

### 3.1 创建练习用设备

```sh
WORK=$(mktemp -d)
printf '本次练习目录：%s\n' "$WORK"
STATE="$WORK/plain"
"$BIN" init --state "$STATE" --device dev01
"$BIN" status --state "$STATE" --device dev01
```

`init` 只在未置备的目录执行一次。它在**已有、可信的父目录**下创建状态目录，登记身份和参数，写入一致的配置快照。期望输出含 `"result":"provisioned"`、`"product_id":"link_lab"`、`"display_name":"链路练习台"`、`"revision":"1"`。普通启动缺库不会自动创建新库。

`status` 打开同一目录，运行一轮采样，输出一行 JSON 后停止。想只看重点：

```sh
"$BIN" status --state "$STATE" --device dev01 | python3 -c '
import json, sys
x = json.load(sys.stdin)
print(x["display_name"], x["revision"])
print(x["metrics"]["link.main.online"])
print("可见指标：", sorted(x["metrics"]))
'
```

- `link.main.online` 的 JSON 值为 `null`，质量 `unavailable`，原因 `missing`（Python 打印 `None`）。空适配器 `NoLink` 没有探测或发送数据，不要把“没有来源”显示为“链路断开”。
- `values` 是当前有效值，`overrides` 只放现场明确设置的值。`logs` 是有上限的进程内日志，不是可永久查询的历史库。CPU 首次采样没有差值；要看后续结果，用 `run`，不要循环启动 `status`。
- `status`、普通 `run` 默认按只读方式打开。看到 `writable:false` 不代表磁盘坏了。维护命令另行取得写入许可。

### 3.2 验证设置与复位

```sh
"$BIN" set --state "$STATE" --device dev01 --key project.display_name --value '机房一'
"$BIN" status --state "$STATE" --device dev01
"$BIN" reset --state "$STATE" --device dev01 --key project.display_name
"$BIN" run --state "$STATE" --device dev01 --samples 3
```

`set` 返回 `saved`，下一次 `status` 应显示“机房一”、修订 `"2"`。复位后出厂名恢复，修订为 `"3"`，`run` 每隔约 2 秒输出一次，共三行；不加 `--samples` 会持续运行，按 Ctrl+C 停止。每次调用都是新进程，这证明**跨进程持久化**，不是断电测试。停服再执行维护操作；不要在运行时用数据库工具直接改表。

明确设置为与出厂名相同，等于“以后固定用这个值”；`reset` 才是“以后跟随新的出厂默认值”。`project.display_name` 已由配置服务添加，不可重复声明。下节要更改**定义**，因此会另建一份测试状态，不复用 `$WORK/plain`。
## 4. 动手：配置一个提示线，增加一个只读模块

**目标**：还是同一份框架。给练习项目增加一个数值配置 `lab.main.warn_ms`，再把**内存练习样本** 420 ms 变成两个状态：`lab.main.rtt_ms` 是 420，`lab.main.slow` 表示“是否达到提示线”。默认线 500 → 否；改成 400 → 是。它不会测量或控制任何网络，不是卫星或设备实测数据。不要把练习输入带上板。

### 4.1 新增项目私有头文件

在 `products/link_lab/` 新建 `lab_module.hpp`，复制下面**完整**的代码块。不要把它放进 `sdk/` 或原版 `starter/`。这是一个小型的纯头文件模块，现有 `product.cpp` 会包含它，无需改 CMake。

<!-- tutorial:module -->
```cpp
#pragma once
// 职责：演示一个只读观察模块。只读取快照和提示线，不改数据库，不访问设备。
#include "app/product.hpp"
#include "sdk/communication.hpp"
#include <chrono>
#include <utility>

namespace embfw::lab {
using Source = comm::Status (*)() noexcept;

// 仅供本机练习：每次构造一份新的内存记录。真实适配器绝不能给旧记录刷新时间戳。
inline comm::Status fixture() noexcept {
    comm::Status s;
    s.state = comm::LinkState::online;
    s.observed_at = comm::Clock::now();
    s.rtt_ms = 420;
    return s;
}

inline void install(Product& p, const ProductPorts& ports, Source read) {
    Field f;
    f.key = "lab.main.warn_ms";
    f.label = "练习提示线";
    f.type = "integer";
    f.unit = "ms";
    f.min = 10;
    f.max = 5000;
    f.step = 10;
    f.default_value = 500;
    f.hot = true;  // 只影响下一次显示，不涉及硬件副作用
    p.config.fields.push_back(f);

    ModuleSpec m;
    m.module = "lab.main";
    m.label = "内存练习（非实测）";
    m.required = false;
    m.config_keys.insert(f.key);

    MetricDef rtt;
    rtt.id = "lab.main.rtt_ms";
    rtt.label = "练习往返时间";
    rtt.type = "number";
    rtt.unit = "ms";
    rtt.minimum = 0;
    rtt.threshold_key = f.key;
    MetricDef slow;
    slow.id = "lab.main.slow";
    slow.label = "练习值达到提示线";
    slow.type = "boolean";
    slow.widget = "status";
    m.metrics = {rtt, slow};

    // 装配时只保存函数。运行时才读取配置，同一次采样只取一份配置快照。
    m.sample = [snapshot = ports.snapshot, read, key = f.key,
                a = rtt.id, b = slow.id]() -> std::vector<Reading> {
        const auto cfg = snapshot();
        const auto s = read ? read() : comm::Status{};
        const auto now = comm::Clock::now();
        auto absent = [&](const char* quality, const char* reason) {
            return std::vector<Reading>{
                {a, {}, quality, reason, cfg->revision},
                {b, {}, quality, reason, cfg->revision}
            };
        };
        if (s.state != comm::LinkState::online) return absent("unavailable", "no_data");
        if (!s.observed_at || !s.rtt_ms) return absent("waiting", "no_sample");
        if (*s.observed_at > now) return absent("invalid", "invalid_sample");
        if (!s.fresh(now, std::chrono::seconds(6))) return absent("stale", "stale");
        const double ms = static_cast<double>(*s.rtt_ms);
        const int limit = cfg->values.at(key).get<int>();
        return {{a, ms, "ok", "", cfg->revision},
                {b, ms >= limit, "ok", "", cfg->revision}};
    };
    p.modules.push_back(std::move(m));
}
} // namespace embfw::lab
```

### 4.2 接上入口，不修改框架

只改 `products/link_lab/product.cpp` 中**两处**：

1. 在 `#include "link_port.hpp"` 下一行加：

<!-- tutorial:include -->
```cpp
#include "lab_module.hpp"
```

2. 在 `compose()` 函数的 `return p;` 上一行加：

<!-- tutorial:register -->
```cpp
    lab::install(p, ports, &lab::fixture);
```

不要删掉原来的 `NoLink`。它和练习模块是两个独立实例，`link.main.online` 仍应未知。实际项目换掉 `fixture`，也要改掉 **lab/练习** 这些标识；不要把这个临时库当作现场库。

**为什么这样接？**

- 单独的 `Field` 声明决定写入规则。这里可填 10、20、…、5000，单位毫秒；不是“任意浮点数”。`hot=true` 只适合不产生外部副作用、由快照替换即可生效的值。命令行 `set` 仍是停服维护，下一次启动再验证。
- `ModuleSpec` 声明模块，`MetricDef` 声明输出，`Reading` 是这一次的值。指标必须属于 `lab.main`，配置引用要在同实例 `config_keys` 中登记。控件按定义渲染，不需要在网页中添加项目 ID 分支。布尔状态用 `bool`，普通数值用 `double`；大计数用 `uint64` 和 `std::uint64_t`，JSON 表示为十进制字符串。
- `Source` 是取数函数；`ports.snapshot` 是取配置函数，**不是软件启动时已经读好的值**。回调按值捕获它们，不能捕获即将离开作用域的 `&ports`、`&p` 或局部对象引用。采样只读一份 `cfg`，输出两行的 `config_revision` 均取自它，避免把不同版本的配置混入一次判断。
- 读取不到、过期、数值为 0 是三种不同情况。`!s.rtt_ms` 判断的是可选值是否存在，已知为 0 仍有效。即使缺值也要给每个声明的指标提供结果；不能用 0 或 `false` 代替未知。
### 4.3 重新编译，用新状态目录运行

下面承接第 2～3 节的终端。如果换了终端，先回到源码根目录，重新指定 `BIN="$PWD/build/link_lab/link_lab"` 和刚才实际的 `WORK` 路径。变量丢失且练习数据无需保留时，可重新 `WORK=$(mktemp -d)` 从全新目录开始。

```sh
cmake --build build/link_lab --parallel 2
STATE="$WORK/with_lab"
"$BIN" init --state "$STATE" --device dev01
"$BIN" status --state "$STATE" --device dev01 | python3 -c '
import json,sys
x = json.load(sys.stdin)
print("提示线", x["values"]["lab.main.warn_ms"])
for k in ("lab.main.rtt_ms", "lab.main.slow", "link.main.online"):
    v = x["metrics"][k]
    print(k, v["value"], v["quality"], v["reason"])
'
```

核对：提示线是 500；`rtt_ms` 是 420，`slow` 是 `False`，两者质量均为 `ok`；原来的 `link.main.online` 仍为 `None unavailable missing`。**新增字段改变了定义摘要**，不能在旧的 `plain` 目录上强行初始化。真实设备升级走第 10 节。

## 5. 做四个实验，确认写进去的配置真的被模块使用

依次执行，在每个 `status` 的 `metrics` 中找 `lab.main.slow`。这里的 `405` 是**有意输入的无效值**，预期终端返回非零；若终端开启了遇错退出，请逐条运行或使用下方自动脚本。

```sh
KEY=lab.main.warn_ms
"$BIN" set --state "$STATE" --device dev01 --key "$KEY" --value 405
"$BIN" status --state "$STATE" --device dev01
"$BIN" set --state "$STATE" --device dev01 --key "$KEY" --value 400
"$BIN" status --state "$STATE" --device dev01
"$BIN" set --state "$STATE" --device dev01 --key "$KEY" --value 420
"$BIN" status --state "$STATE" --device dev01
"$BIN" reset --state "$STATE" --device dev01 --key "$KEY"
"$BIN" status --state "$STATE" --device dev01
```

| 输入 | 应看到的有效值 | 样本是否达线 | 为什么 |
|---|---:|---|---|
| 405 | 500 | 否 | 没有落在 10 ms 步长上，返回错误及字段名，修订不变 |
| 400 | 400 | 是 | 420 大于 400，退出再读仍然成立 |
| 420 | 420 | 是 | 判断条件是“大于或等于” |
| 复位 | 500 | 否 | 删除现场覆盖，回到出厂值 |

别只核对写入命令的返回值。还应核对新进程里 `values`、`overrides`、样本自己的 `config_revision` 和当前 `revision`。上面是停服修改再读，二者应一致；在线采样时，刚保存的配置与上一轮样本可能暂时版本不同。

**不想手敲全部练习？** 在原始源码根目录执行：

```sh
python3 -B tests/tutorial_smoke.py
```

该脚本从本文第 4 节提取三段 C++，在全新的临时副本中生成工程、编译、置备，再跑上表的判断。它不改你创建的项目，也不会运行文档中的任意 shell 命令。结尾应为：

```text
PASS tutorial: 420 ms; 500=false, 405 rejected, 400=true, 420=true, reset=false
```

如果脚本通过而你自己的工程失败，优先比较 `product.cpp` 的包含与注册位置、`lab_module.hpp` 的字段和编译目标。脚本使用原模板验证教程，不会自动修复你的工程。

## 6. 从练习模块换成真实的只读数据源

**实际项目应另建目录，不把练习值改个名字就上线。** 保留出厂定义与现场配置的分层，去掉练习数据。先完成 [项目设计卡](Starter.md) 后，再决定只需读取状态还是还要收发数据。

| 想做什么 | 建议从哪里接入 | 第一轮验收 |
|---|---|---|
| 只看 IP 连接状态 | 由现有连接管理器发布只读快照，把有效状态映射到 `comm::Status` | 未接入、等待首样本、已知离线、在线和过期能区分 |
| 只看已有民用卫星终端状态 | 由获授权的终端 SDK 提供方发布快照，适配器统一时间与单位，无需在网页里接 SDK | 缺失指标保持未知；过期不能显示为最新；不因浏览器刷新增加设备调用 |
| 业务还需交换数据 | 先确认 `Link` 的能力和每次字节上限，再分别设计编解码与业务处理 | 用内存替身验证短读、边界、背压、超时、退出；真实会话另测 |

### 6.1 只读入口

先看 [Communication.md 第 2 节](Communication.md) 的 `SnapshotLink`。将它放入**自己的工程**，编写 `embfw::comm::Status read_snapshot() noexcept`，再把 `product.cpp` 中的 `std::make_unique<comm::NoLink>()` 换成 `std::make_unique<project_link::SnapshotLink>(&read_snapshot)`，记得包含头文件。该函数只读取已有缓存；如果厂商调用可能阻塞或抛异常，让独立的拥有者处理采集和超时，向这里提供有界且线程安全的只读副本。不要让两个模块同时持有并操作同一个可变连接。

| 观测 | 默认在线指标 | 排查方向 |
|---|---|---|
| 未绑定驱动 | `null / unavailable / missing` | 默认空模板的预期状态 |
| 适配器已开、未取到观测时间 | `null / waiting / no_sample` | 查看第一批数据是否到达 |
| 已关闭的适配器 | `null / unavailable / not_available` | 关闭是生命周期终态，不等于等待首样本或已知离线；按产品策略重新创建实例 |
| 新鲜且明确离线／在线 | `false` 或 `true`，质量 `ok` | 仅代表状态来源给出的判断，不等于业务送达 |
| 观测时间来自未来 | `null / invalid / invalid_sample` | 检查时钟源，不能把设备日历时间与主机单调时钟相减 |
| 观测已超过模板的 6 秒窗口 | `null / stale / stale` | 检查生产者更新时间和资源预算；不要每次查询就重置时间 |

`observed_at` 是本机单调时钟记录的**观测时间**，不跨重启比较。`age_ms` 是框架发布的样本年龄，不自动反映终端内部缓存年龄。模板每约 2 秒采样，源更新慢时要同时设计源数据有效期、模块周期和指标过期阈值。丢失量 `loss_permyriad` 用万分比，100 代表 1%；往返时间用 ms；`snr_db` 为 dB，`rx_level_dbm` 为 dBm。来源不明就留空，不做单位猜测。

### 6.2 需要扩展时，按职责增加文件

以下为**你可以创建的文件**，不在空模板里，按需添加：

```text
products/<id>/
  product.cpp         只装配和声明
  link_port.hpp       只将可见状态转换为指标
  board_source.cpp    独占设备 SDK，处理其生命周期，发布有时间戳的快照
  codec.cpp           按产品格式在受限字节与类型之间转换，无 I/O
  policy.cpp          处理业务时效、队列满、重复和结果确认
```

新增源文件才在产品目录的 `CMakeLists.txt` 里追加实际文件，例如 `target_sources(${product_target} PRIVATE board_source.cpp)`。只有产品需要的 SDK，用该目标的 `PRIVATE` 依赖；不增改框架公共依赖。只看状态的项目不需要编解码和收发层。

- **生命周期**：`probe → prepare → start → sample → stop → release`。在启动回调或受控的任务中获取资源；失败路径也要回收已分配部分。不要在 `compose()` 中开设备：维护命令同样执行装配。运行时停机会等待在途任务退出，所以不要在采样回调里调用 `Runtime::stop()`，也不能让驱动无限等待。
- **依赖与降级**：`requires_modules` 影响依赖就绪和采样，`optional_modules` 不替代必需条件。可选链路失败时保留诊断；确实不能缺少的功能才设为必需。多链路用稳定的 `main`、`backup` 等实例标识，不用注册次序编号。
- **收发边界**：只读时保持 `Framing::none`。字节流只消费返回的有效长度，数据报不能把不完整帧当成功。缓冲区仅借用到本次调用返回；`would_block` 应暂停上游或延后处理并设置队列上限，不能忙等。一次操作使用同一单调绝对截止时间，不能每次重试都获得完整新预算。端口不会代替驱动强制中断阻塞调用。
- **结果边界**：`send` 成功只说明本地接收了指定字节，不说明对方处理成功。必要时由产品定义回执、重放窗口和未知结果核对。不要在日志或配置中存凭据、完整报文或设备私钥。

## 7. 可选：让自己的字段出现在同一套网页上

这一步只验证**开发机本机**的管理入口，**不是**让外部电脑访问板卡。无 Web 版本依然能独立工作。先完成第 4 节，确认 `$WORK/with_lab` 已置备，关闭占用该目录的进程。需要 OpenSSL 3.0 或更高版本的开发头与库、`openssl` 命令和支持 TLS 的 curl。核对电脑时间后，在原终端执行：

```sh
cmake -S . -B build/lab_web -DEMBFW_PRODUCTS=link_lab -DEMBFW_WEB=ON -DBUILD_TESTING=OFF
cmake --build build/lab_web --parallel 2
sh tools/gen-demo-tls.sh "$WORK/tls"
printf '给另一个终端的目录：%s\n' "$WORK"
./build/lab_web/link_lab run --state "$WORK/with_lab" --device dev01 \
  --web-demo 8443 --tls-dir "$WORK/tls" --ui-dir web/ui --trust-demo-clock
```

脚本只创建新的测试证书目录。若从 0.3.0 迁入、证书缺少密钥标识或已过期，按 [严格验收步骤](Acceptance.md) 在**另一个新目录**整套换证，服务和客户端都要换，用原来的状态目录即可。重复启动同一演示时直接运行最后一条，不要重复置备或重建同名证书。打开第二个终端，将第一行替换为上面打印的目录：

```sh
WORK=/tmp/替换为刚才打印的目录
curl --fail --silent --show-error --noproxy '*' \
  --cacert "$WORK/tls/ca.crt" --cert "$WORK/tls/observer.crt" --key "$WORK/tls/observer.key" \
  'https://127.0.0.1:8443/api/v1/status?module=lab.main'
```

预期返回 `ok:true`，`items` 中有 `lab.main.rtt_ms` 和 `lab.main.slow`。即便 `healthy:false` 也先看每个指标的质量，未接入的默认链路仍会影响整体健康。CLI 的 `metrics` 是按 ID 索引的对象；Web 的 `items` 是授权后的分页数组，两边格式不同。要用浏览器看页面，按 [API 证书步骤](API.md) 在独立、可销毁的测试配置导入对应证书，再打开 `https://127.0.0.1:8443/`。不要双击 HTML、全局信任演示根、关闭证书验证或转发至局域网。

- 观察者只能查看获准状态和日志；维护员可看配置和预览；管理员要显式启用才可提交。默认只读。只在临时测试目录内验证写入时，Ctrl+C 后在启动命令末尾加 `--allow-demo-write`，使用独立的管理员测试身份，先预览再确认。
- 两个页面同时编辑时，后提交的旧基线可能收到 409。重新读取并比较，别盲目重试。断线后也要核对回执与当前值。
- 若修改了共用 HTML、CSS 或 JS，需重建并使用配套的 `--ui-dir`；服务启动时核对资源摘要。管理面与业务链路独立，启用管理页不会把 `NoLink` 变成网络驱动。

## 8. 看懂一次状态查询，找到该打断点的文件

为便于调试可另建 `build/debug_lab`，在第 2 节配置命令中改变 `-B` 目录并加 `-DCMAKE_BUILD_TYPE=Debug`。将运行参数指向第 4 节的练习目录，调试前关闭演示 Web。按下面顺序设置断点：

| 想确认什么 | 文件与观察点 |
|---|---|
| 哪个工程被链接了？ | `product.cpp → compose()`，检查产品 ID、字段、实例 ID；此时尚不能取快照。 |
| 配置从哪里来？ | `app/application.cpp` 创建 `ConfigStore`，查看选中的目录、读写模式以及打开是否成功。 |
| 模块真的被调了吗？ | `lab_module.hpp` 的 `m.sample`，先看 `cfg->revision`、`limit`、`s.rtt_ms`，再在 `runtime/sample_batch.cpp` 查看返回类型和完整 ID。 |
| 程序看到了，网页却没有？ | 先看 `app/report.cpp` 输出，再看 `web/transport/query.cpp` 的可见范围与分页，最后看 `web/ui/app.js` 的控件与会话。不要扩大角色权限来掩盖配置问题。 |

输出中的 `logs` 只接受受控事件模板。在产品回调中按值捕获 `ports.log`，对**已注册的模块实例**在状态发生变化时记录 `RuntimeEvent`，而不是每个周期拼接任意字符串。日志有容量上限，`log_gap` 表示历史可能不完整。采样时长包含调试暂停；断点导致超时不一定是设备异常。详见 [源码导读](SourceMap.md) 和 [运行时](runtime.md)。

## 9. 从主机迁移到目标板

**不要部署含练习模块的 `link_lab`。** 以下另建 `board_app`，再次从空模板开始。先为目标板选定真实的驱动和状态源。即使尚未接设备，也能先验证无 Web 的空骨架。离线编译与板上本机运行不要求公网；要与另一设备交换数据，仍须具备相应的本地或业务通信链路。

### 9.1 选工具链而不混入主机库

确认 CPU 架构与字节序、ARM 浮点 ABI、libc、动态加载器和板厂开发环境。**BSP** 是板厂支持包，**sysroot** 是编译器查找目标头文件和库的一棵目录树；从板子复制出的精简运行根文件系统通常不完整。优先使用板厂自带 CMake 工具链文件。使用框架通用模板时，下面以 AArch64 为例，先把绝对路径和编译标志换成板厂确认的值，不能照搬到 ARM32。

```sh
python3 tools/new_project.py board_app '通信应用'
PREFIX=/opt/my-bsp/bin/aarch64-linux-gnu-
SYSROOT=/opt/my-bsp/sysroot
"${PREFIX}g++" -dumpmachine
test -d "$SYSROOT/usr/include" && echo '已找到目标开发头目录'
```

前缀保留末尾连字符。上面找不到编译器或目标目录时先停止核对。若使用较旧 ARM 工具链，还需验证 C++17 标准库是否含可用的 `std::from_chars`、`std::variant` 和 `std::optional`；只看 `-std=c++17` 是否被接受并不足够。

```sh
cmake -S . -B build/board64 \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/linux-cross.cmake" \
  -DEMBFW_PROCESSOR=aarch64 -DEMBFW_PREFIX="$PREFIX" -DEMBFW_SYSROOT="$SYSROOT" \
  -DEMBFW_CPU_FLAGS='-march=armv8-a -D_FILE_OFFSET_BITS=64' \
  -DEMBFW_PRODUCTS=board_app -DEMBFW_WEB=OFF -DBUILD_TESTING=OFF \
  -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build/board64 --parallel 2
cmake --install build/board64 --prefix "$PWD/out/board64"
python3 -B tests/acceptance/elf_inventory.py out/board64/bin/board_app
```

这是**待按 BSP 替换的命令模板**，不是已在你板卡上运行的记录。切换到 ARMv7 时单独创建构建目录，核对硬浮点、VFP、目标指令集和可能的 `libatomic` 依赖，见 [移植手册](Porting.md)。工具调用 GNU readelf，既不执行目标程序，也不自动核准 rootfs。逐项核对输出中的 `elf.Machine`、`interpreter`、`direct_needed`、`required_versions` 及其间接依赖。静态链接 liblsx 和 SQLite 不等于程序完全静态。不要用软链接冒充另一版本的运行库。

### 9.2 上板前后怎样分工

1. **镜像维护者**：通过受控镜像流程部署安装树中的应用与许可文件，保留匹配的运行库。程序分区可只读。配置目录的父目录必须可信；准备独立持久分区、非特权服务账户、可用的随机源、单调时钟和文件锁。不要把个人测试数据库、演示证书和主机工具拷过去。
2. **首次置备者**：仅限确认可初始化的试验板。假设程序部署在 `/opt/board/bin/board_app`，`/data/board` 已挂载、归服务账户管理，设备标签由受控流程分配。以下示例中的 `unit001` 不能作为生产身份验证机制。先确认持久目录和设备匹配，再用该普通账户执行一次：

   ```sh
   /opt/board/bin/board_app init --state /data/board/state --device unit001
   /opt/board/bin/board_app status --state /data/board/state --device unit001
   ```

3. **日常启动**：按同一身份运行 `/opt/board/bin/board_app run --state /data/board/state --device unit001`。启动脚本中**不写自动 init**。让进程管理器等待持久分区先挂载，限制输出文件大小与轮转，允许正常停止。停机后再进行离线维护。
4. **板级验收**：从只读状态开始，核实状态目录权限（0700，文件由服务账户独占）、可用空间、驱动开销、采样抖动、CPU、峰值内存、文件描述符和长时间运行；再在隔离试验环境验证授权写入、备份恢复和断电。不要把主机重启进程当作真实断电，也不要在运行中的现场设备做破坏性试验。

## 10. 什么时候继续用旧库，什么时候迁移？

| 你改了什么 | 正确操作 |
|---|---|
| 只改设备上的显示名或现有低风险参数 | 使用 `set` 或 `reset`，不重编也不重复置备。 |
| 0.2.0 / 0.3.0 原版空模板升级到 0.3.1，身份与定义未变 | 开发配对标签仍是 `skeleton-0.2.0`，与软件版本不同。先按 [验收手册](Acceptance.md) 用临时状态和两个独立程序验证；不据此保证自定义工程、任意旧版或二进制 ABI 兼容。 |
| 改字段、类型、单位、默认值、约束或程序配对 | 新开发用独立新目录；已有设备必须先停服、备份、核对版本，按 [存储手册](Storage.md) 对副本实施显式迁移。接口是 `ConfigStore::upgrade` 和 `restore_previous`，不是通用 CLI 命令。 |
| 产品或设备 ID 不同、存储损坏、清单与程序不匹配 | 停止写入，核对合法的设备、程序和备份。不能通过删库、改摘要或重新初始化解决。 |

## 11. 常见问题速查

| 看到什么 | 先做什么 |
|---|---|
| 找不到项目或链接了 `starter` | 确认位于源码根目录，核对 `products/<id>/CMakeLists.txt` 和 `-DEMBFW_PRODUCTS=<id>`，检查命令运行的是哪个构建目录里的程序。 |
| 编译时报 `charconv`、`from_chars` 或链接符号缺失 | 核对编译器、目标 C++ 标准库和 sysroot 是同一套 SDK；换工具链时换新构建目录。 |
| `STATE_LOCKED` / `STATE_NOT_EMPTY` | 停止使用同一目录的运行进程；旧库只做 `status`，新实验换目录。不要删除锁。 |
| `STATE_PERMISSIONS` / `IDENTITY_MISMATCH` | 核对当前账户、目录所有者和权限、产品 ID 与设备 ID，别通过提权修改运行身份。 |
| `DEFINITION_MISMATCH` | 确认不是用扩展后的程序打开第 3 节的旧定义目录；按第 10 节决定是否迁移。 |
| 新指标没有出现 | 检查是否调用了注册函数、模块和指标 ID 是否同实例、声明与实际采样条数和类型是否相同，再看质量和读取权限。 |
| 提交了但状态未变 | 区分 `saved`、`unchanged` 和结果未知；对照配置、运行、采样修订，确认采样确实使用了新的只读快照。 |
| TLS 握手失败、`Missing Authority Key Identifier` 或找不到网页 | 确认是 Web 构建、证书配套、时间正确、地址为 127.0.0.1、UI 为同一版；不能关闭校验。 |
| 文件明明存在，上板却报 `not found` 或 `Exec format error` | 在开发机核对 ELF 架构和解释器路径、运行库及其版本，不在主机直接执行 ARM 程序。 |

**真正开始项目时**：换一个稳定 ID 创建干净工程，按 [设计卡](Starter.md) 填明边界，先用无设备用例锁定缺失与离线语义，再接入一条只读链路。每增加一种能力，都给自己的产品目录补一组独立验收用例，不把业务假设写入公共模块。
