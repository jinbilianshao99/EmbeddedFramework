# EmbeddedFramework 0.3.1 · 嵌入式 Linux 通信开发骨架

一套可二次开发的 C++17 骨架，含项目生成器、运行时、SQLite 配置、日志和可选设备管理页。项目目录里只有一个空模板。它没有默认监听端口，也不会替你决定使用哪种网络协议或卫星终端 SDK。

| 我想…… | 从这里开始 |
|---|---|
| 跑通一个新工程，查看配置和链路状态 | 按下方第 1、2 节操作 |
| 跟着做一次完整的嵌入式应用开发 | [开发教程：从空工程到板级验收](docs/DeveloperTutorial.md) |
| 查找文件，弄清一个对象为什么在这里创建或释放 | [按模块查源码和职责](docs/SourceMap.md) |
| 规划自己的项目、填写接口和设备条件 | [项目设计卡](docs/Starter.md) |
| 已有 0.2.0 / 0.3.0 项目，考虑升级 | [改动与兼容边界](CHANGELOG.md) |

## 框架和项目各做什么

| 框架已经提供 | 你的项目决定 |
|---|---|
| 模块依赖、启动/退出、采样调度、系统状态和有界日志 | 要接入的模块、驱动、指标含义、故障策略 |
| C++ 声明配置，首次初始化写入 SQLite，保留现场覆盖 | 出厂名称、配置定义、关联校验和版本迁移 |
| 可替换链路接口，区分状态、字节流与数据报 | IP 连接方式或厂商 SDK、报文格式、队列、重试和业务确认 |
| 可选离线通用网页及回环双向 TLS 演示 | 经审核的现场部署、证书置备、传输策略及权限 |

**未接入通信适配器并不是断网。** 默认 `NoLink` 不打开设备，不发包，不自动连接。程序从运行它的 Linux 读取系统指标。链路在线值保持未知，直到你明确接入状态源。Web 是独立管理入口，不是业务通信栈。

## 1. 直接创建自己的项目

在 Linux 电脑解压并进入当前目录，用普通用户执行。需要 C/C++17 工具链、CMake 3.18+ 和 Make 或 Ninja。生成器与集成测试需要 Python 3.8+，**目标板不依赖 Python**。已附 [liblsx v0.8.5 候选源码和 SQLite 3.48.0](vendor/README.md)，默认构建不下载依赖，不需要数据库服务。

下面创建 `my_link`，给它取名“我的通信终端”。命令只新增当前工程的 `products/my_link/`，不修改公共代码或网页。同名目录存在时会拒绝覆盖。没有 Python 时，按 [手动复制步骤](docs/Starter.md) 操作即可。两种方式只选一种。

```sh
python3 tools/new_project.py my_link '我的通信终端'
cmake -S . -B build/my_link -DEMBFW_PRODUCTS=my_link -DBUILD_TESTING=OFF
cmake --build build/my_link --parallel 2
```

在同一终端试运行。首次置备使用一个新的临时目录，不会修改系统配置。输出是一行 JSON。

```sh
BIN=./build/my_link/my_link
WORK=$(mktemp -d)
"$BIN" init   --state "$WORK/state" --device dev01
"$BIN" status --state "$WORK/state" --device dev01
```

核对 `product_id` 为 `my_link`、`display_name` 为“我的通信终端”。查看 `metrics["link.main.online"]`：值应为 `null`，质量为 `unavailable`，原因为 `missing`。这是尚未接线的正常起点；网页汇总可能显示降级，并不是认定网络断开。第一次 CPU 读数也可能处于等待状态，不能用 0% 填充。

## 2. 从这三个文件开始写业务

| 新建目录中的文件 | 第一步 |
|---|---|
| `products/my_link/product.cpp` | 在 `compose()` 登记配置和模块。只做装配，不开网络、不拿尚未创建的配置快照。 |
| `products/my_link/link_port.hpp` | 使用 [通信模板](docs/Communication.md) 对接自己的状态来源，替换 `NoLink`。先接只读快照，再按需扩展收发。 |
| `products/my_link/CMakeLists.txt` | 增加本项目自己的实现文件或 SDK，不要把私有依赖加到公共核心。 |

建议保持 `products/starter/` 原样以供复制和回归。生成器要求 ID 以小写英文字母开头，可含数字和下划线，最长 32 字符。显示名用 1 至 96 个 UTF-8 字节的可见文本。**产品 ID 是持久身份，不要用显示名替代。** 编译后的项目不会自动适配另一份配置库。用户现场改名无需重新编译：

```sh
"$BIN" set --state "$WORK/state" --device dev01 --key project.display_name --value '机房一'
"$BIN" status --state "$WORK/state" --device dev01
"$BIN" reset --state "$WORK/state" --device dev01 --key project.display_name
"$BIN" run --state "$WORK/state" --device dev01 --samples 3
```

预期先看到“机房一”，复位后又显示出厂名。省略 `--samples` 时会持续运行，按 Ctrl+C 停止。维护改名需先停服，不能重新初始化或手改数据库。开发时修改配置定义后，用新的临时目录试验，生产升级须设计迁移。临时目录只能验证跨进程保存，不保证断电后保留。

**新手接下来请看 [完整开发教程](docs/DeveloperTutorial.md)**，它采用单独的练习工程。不要在同一个目录重复派生同名项目。

**按需查阅**：[完整上手指南与项目设计卡](docs/Starter.md) · [通信接口](docs/Communication.md) · [模块与日志](docs/runtime.md) · [配置与回退](docs/Storage.md) · [板级移植](docs/Porting.md)。

## 3. 可选：试运行通用管理网页

额外需要 OpenSSL 3.0 或更高版本的开发包和 `openssl` 命令。默认构建完全不包含 Web。启用后依然要显式指定证书、目录和端口；开发模式只监听本机 `127.0.0.1`，使用双向 TLS 1.3，默认只读。不要把该服务转发至局域网或生产网络。

**从 0.3.0 升级？** 本版脚本显式加入证书密钥标识。若此前遇到 `Missing Authority Key Identifier`，仅重新编译不能修复磁盘上已有的证书。请为演示换用一套新目录中的 CA、服务端和个人证书，浏览器测试配置也要配套更新。不要清空设备数据目录，不要跳过证书校验。详见 [复验清单](docs/Acceptance.md)。

以下承接第 1 节已创建的 `my_link` 和同一终端的 `WORK`；先核对电脑时间正确、无其他进程使用该状态目录：

```sh
cmake -S . -B build/my_link_web -DEMBFW_PRODUCTS=my_link -DEMBFW_WEB=ON -DBUILD_TESTING=OFF
cmake --build build/my_link_web --parallel 2
sh tools/gen-demo-tls.sh "$WORK/pki"
printf '第二个终端使用 WORK=%s\n' "$WORK"
./build/my_link_web/my_link run --state "$WORK/state" --device dev01 \
  --web-demo 8443 --tls-dir "$WORK/pki" --ui-dir web/ui --trust-demo-clock
```

另开终端，替换下面第一行的目录，验证观察者可以读取状态：

```sh
WORK=/tmp/替换为刚才打印的目录
curl --fail --silent --show-error --noproxy '*' --cacert "$WORK/pki/ca.crt" \
  --cert "$WORK/pki/observer.crt" --key "$WORK/pki/observer.key" \
  https://127.0.0.1:8443/api/v1/status
```

浏览器需要个人证书和独立测试信任库，不能直接双击 HTML。参照 [API 和证书说明](docs/API.md)（此处把文档中的 `TLS` 指向 `"$WORK/pki"`），再看 [面板使用](docs/UI.md)。管理页面无 CDN、Node.js 服务或公网要求。不要跳过证书验证。此入口不提供生产远程访问或厂商设备控制。

## 4. 验证与进阶

如果只想检查框架，不必创建项目。在未修改的源码根目录执行：

```sh
cmake -S . -B build/plain -DEMBFW_WEB=OFF -DBUILD_TESTING=ON
cmake --build build/plain --parallel 2
(cd build/plain && ctest -N && ctest --output-on-failure)
```

这次默认构建 `starter` 和测试，而不是你的项目。完整主机环境下无 Web 有 5 组测试，启用 Web 有 7 组（包括前 5 组），缺少 Python 或 openssl 命令时部分测试不会注册。详见 [复验清单](docs/Acceptance.md)。若已按第 3 节编译自定义项目，复验原始 Web 模板时请另用新目录，例如 `build/web`，避免混用缓存。

要核对本次交付是否标明了每个自有源文件的职责，使用完整源码包，在开发机执行：

```sh
python3 -B tests/acceptance/framework_contract.py --with-map
```

该检查只核对自有代码的文件说明、直接引用边界和源码清单。不处理第三方归档，也不能代替编译或实机验收。

**从 0.2.0 / 0.3.0 迁移**：先看 [版本说明](CHANGELOG.md)。未改变身份、配置定义和配对方式的原模板可以在停服备份后验证旧数据副本。不要对已初始化的目录重跑 `init`。

从 0.1.0 迁移：旧版业务演示和历史配置没有并入这份骨架。请保留旧工程与数据，不要在旧库上直接运行新版。实际板卡需按 BSP 重新构建，并逐项确认身份、存储、驱动、资源与掉电边界。本框架不包含可直接部署的卫星设备程序。
