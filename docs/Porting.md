# 从框架迁移到目标板

0.3.0 是**开发框架**，网络与民用卫星通信使用同一套通用端口。它不知道你的终端型号、报文、调制参数或组网方案。先让无 Web 的组合通过测试，再评估真实设备上的权限、持久化与管理面。

## 1. 从什么文件读起

| 想改什么 | 入口 | 边界 |
|---|---|---|
| 项目名、初始值及模块组合 | [项目入口](../products/starter/product.cpp)、[新项目手册](Starter.md) | 先复制到自己的项目目录，再改代码 |
| 通信数据和样本质量 | [链路端口](../sdk/communication.hpp)、[通信接口手册](Communication.md) | 默认空适配器不收发，不模拟成功；自行对接已有 SDK |
| 启动策略、命令行和输出 | [主程序](../app/main.cpp)、[注入端口](../app/product.hpp) | 开发启动器不等于现场置备，硬件部署须另做可信启动策略 |
| 注册模块 | [运行时契约](../sdk/runtime.hpp)、[运行时手册](runtime.md) | 声明标识、量程、精度、周期、资源上限及控件绑定 |
| 配置及持久化 | [ConfigStore](../sdk/config.hpp)、[配置手册](Storage.md) | 低频、类型化、单写入者。业务只读快照 |
| 系统采集、定时器和 SQLite | [Linux](../adapters/linux/status.cpp)、[liblsx](../adapters/lsx/scheduler.cpp)、[配置仓储](../adapters/sqlite/config.cpp) | 与板级实现、BSP 和文件系统核对 |
| 管理网页 | [API](API.md)、[公共资源](../web/ui/) | 按能力渲染；产品配置不含可执行内容 |

## 2. 从一个项目切换到另一个

复制完成后，用 `-DEMBFW_PRODUCTS=my_link` 只编译自己的目标；同时构建两个目标时用 `'-DEMBFW_PRODUCTS=starter;my_link'`。每个项目须有唯一的编译期产品 ID，对应独立的设备数据目录。变更项目之前，先使用另一个构建目录和空的测试数据位置。请把额外的源码、链接依赖、配置定义和私有协议留在自己的目录内。

板级部署需要独立审查应用入口、设备授权与资源隔离。禁用演示选项、任意命令行变更设备身份的方式；不要在真实来源失效时自动切到模拟数据。按驱动说明设置最大等待时间，否则线程无法安全回收。框架不提供硬实时控制。

## 3. 在开发机做离线交叉编译

**所需输入：** 目标板对应的 C/C++17 交叉工具链、目标 sysroot（含目标开发头和链接库），以及处理器、浮点 ABI、指令集和 C/C++ 运行库要求。只有一份设备上拷出的精简根文件系统通常不含链接所需的开发文件。优先采用 BSP 提供的工具链文件。如需通用模板，使用 [linux-cross.cmake](../cmake/linux-cross.cmake)。

以下路径是示意，必须替换为实际绝对路径，编译器前缀保留末尾的连字符。使用新的构建目录；切换架构或 sysroot 后不要复用旧缓存。

```sh
cmake -S . -B build/board \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/linux-cross.cmake" \
  -DEMBFW_PROCESSOR=aarch64 \
  -DEMBFW_PREFIX=/opt/my-bsp/bin/aarch64-linux-gnu- \
  -DEMBFW_SYSROOT=/opt/my-bsp/sysroot \
  -DEMBFW_CPU_FLAGS='-march=armv8-a -D_FILE_OFFSET_BITS=64' \
  -DEMBFW_PRODUCTS=starter -DEMBFW_WEB=OFF \
  -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build/board --parallel 2
cmake --install build/board --prefix "$PWD/out/board"
python3 -B tests/acceptance/elf_inventory.py out/board/bin/starter
```

如目标确为 ARMv7-A、硬浮点、VFPv3-D16，可把处理器换成 `armv7l`、前缀换成 `arm-linux-gnueabihf-` 对应绝对路径、标志换成 `-march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard -D_FILE_OFFSET_BITS=64`。若工具链需要独立的 libatomic，且目标 SDK 已提供，可按 BSP 要求加 `-DCMAKE_CXX_STANDARD_LIBRARIES=-latomic`。不能因 CPU 名称相似而照搬标志。

- 默认从 [两份已固定的归档](../vendor/README.md) 针对目标架构编译 liblsx 和 SQLite，不使用现有主机二进制。liblsx 保持一个库，不需要 Boost，不另建 WebSocket 库。静态链接这两项**不意味着整个程序全静态**。为保持原始归档摘要，liblsx 压缩包中保留了上游已有的 `Include/Http/WebToCppConverter` 主机工具。它不是本框架的构建输入；本工程不调用、不安装该工具。请勿把整个依赖展开目录复制到板卡。
- 若需要系统 SQLite，显式选择 `-DEMBFW_SYSTEM_SQLITE=ON`，向工具链提供**同一目标**的 SQLite 开发包（版本至少 3.35，线程安全模式及其他特性须满足配置服务）；单看库文件名不足以证明头与库匹配。另行复验，不用主机开发包冒充。
- 普通 Web 演示构建会把三份 UI 的 SHA-256 嵌入程序，启动时再核验实际内容。安装布局是 `bin/<程序名>` 与 `share/embfw/ui/`；后者只在开启 Web 时存在。部署时将 `--ui-dir` 指向配套目录。不要打包开发机状态目录、测试证书或私钥。
- `elf_inventory.py` 调用 GNU readelf 只读分析，不会执行目标程序。核对字节序、解释器路径、浮点参数约定、指令集、依赖链和版本要求；在持有目标 rootfs 后，还要逐一核对实际加载器及动态库，不能仅比较几个版本字符串。禁止用软链接替代不兼容的运行库。

## 4. 允许上板前的检查

1. 在受控环境运行目标镜像，验证独立非特权账户、单调时钟、随机源、只读程序分区、持久分区、文件锁和同步语义。应用目录为 0700，程序和人员不能任意替换其父目录。本次重构保持配置和资源契约不变，沿用 `skeleton-0.2.0` 作为演示兼容标签，并不等于镜像签名；设备上需有可信的程序和资源选择、签名校验及外部身份来源。
2. 首先只读验证。指定板级内存、闪存、文件描述符、负载、最大允许延迟与抖动。真实输入、运行时缺失能力、设备权限、长时稳定、备份恢复和硬断电必须单独记录。
3. 确认介质、身份和版本迁移条件通过后，才对受限参数开放本机维护。没有可信快照时停机核对，不在故障现场自动初始化，不把临时结果当持久保存。
4. 网络管理还需要受控部署、可靠时钟、受信根、证书签发与撤销、管理网口和传输资源准入。当前只有回环演示，不提供生产远程入口。即便已完成主机测试，未通过板卡准入仍保持关闭。详见 [验收场景](Acceptance.md)。
