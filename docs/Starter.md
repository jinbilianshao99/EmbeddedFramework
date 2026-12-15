# 从空骨架开始二次开发

**把自己的代码放在 `products/<目录名>/`。** 默认的 [starter](../products/starter/product.cpp) 只登记“通信项目”和一个未接入的链路状态口，不带网络协议、终端业务、模拟流量或射频操作。Linux 指标和应用日志由框架提供。没有硬件也能先验证启动、改名、重启、退出。

## 1. 复制一份，只编译自己的工程

先按 [README](../README.md) 核对编译环境。在源码根目录用普通用户操作，下面 **A、B 两种方式任选其一**，不要在同一目录重复创建。

**A. 用生成器**（需要 Python 3.8+，推荐）：

```sh
python3 tools/new_project.py my_link '链路接入工程'
```

**B. 手动复制**（不需要 Python，以下用 Linux 的 `sed`）：

```sh
(
  set -eu
  test ! -e products/my_link || { echo 'products/my_link 已存在，请换一个目录名'; exit 1; }
  cp -R products/starter products/my_link
  sed -i 's/p.config.product_id = "starter";/p.config.product_id = "my_link";/;s/p.config.default_name = "通信项目";/p.config.default_name = "链路接入工程";/' products/my_link/product.cpp
)
```

两种方式都只会生成新目录，不必修改顶层构建文件。继续编译，使用临时目录测试跨进程保存：

```sh
(
  set -eu
  cmake -S . -B build/my_link -DEMBFW_PRODUCTS=my_link -DEMBFW_WEB=OFF -DBUILD_TESTING=OFF
  cmake --build build/my_link --parallel 2
  WORK=$(mktemp -d)
  build/my_link/my_link init --state "$WORK/state" --device dev01
  build/my_link/my_link set --state "$WORK/state" --device dev01 --key project.display_name --value '现场一'
  build/my_link/my_link status --state "$WORK/state" --device dev01
)
```

如果不想用 `sed`，在复制后的 `product.cpp` 手动修改 `p.config.product_id` 和 `p.config.default_name` 两行即可。目录名以小写英文字母开头，后续只用小写字母、数字、下划线。模板的 [CMakeLists.txt](../products/starter/CMakeLists.txt) 自动取目录名为可执行文件名。指定多个工程时用引号保护分号，如 `'-DEMBFW_PRODUCTS=starter;my_link'`。

核对输出：

- `init`：`product_id` 为 `my_link`，`display_name` 为“链路接入工程”。这里只在**空的独立目录**显式置备一次。
- `status`：名称为“现场一”，设备仍是 `dev01`，产品 ID 不变。`project.display_name` 由配置服务自动添加，不要重复注册。正式产品要用稳定 ID、受控设备身份和持久分区，不用本例的临时目录；不能更换 ID 后继续打开旧库。
- `metrics["link.main.online"]`：`quality=unavailable`、`reason=missing`、`value=null` 表示**没有接入适配器**。这是初始预期，不是测得断网。`false` 只用于有新鲜观测且明确离线，`true` 也不是业务送达回执。

## 2. 按需接入四个位置

| 顺序 | 改哪里 | 在接硬件前先确认 |
|---|---|---|
| 1. 产品装配 | [product.cpp](../products/starter/product.cpp) 的 `compose()` | 只声明参数、模块与依赖。初始化和维护命令同样会执行装配，此处不能开设备、收发或访问尚未打开的库 |
| 2. 链路适配 | 实现 [通信端口](../sdk/communication.hpp)，替换 `NoLink` | 先按 [只读接入示例](Communication.md) 接已有 IP 连接或民用卫星终端提供的状态快照；明确来源、时钟、有效期、访问范围。没有数据源就保留空实现 |
| 3. 协议和策略 | 按需增加自己目录中的 `codec.hpp`、`policy.hpp` 及实现文件 | 编解码只处理受限字节与类型，不直接访问设备、网络或 SQLite；应用层独立决定队列、过期、重试、去重和结果核对。纯状态项目不必实现这两层 |
| 4. 指标与网页 | [link_port.hpp](../products/starter/link_port.hpp) 和 [模块契约](../sdk/runtime.hpp) | 定义与回调返回的指标一一对应；使用已有控件时只改产品模块，不复制公共页面。不要把管理入口当作业务链路 |

新增的 `.cpp` 在**产品目录**的 `CMakeLists.txt` 里用 `target_sources(${product_target} PRIVATE codec.cpp policy.cpp)` 显式列出，只写实际存在的文件。若要同时观察两条链路，分别创建适配器实例并使用稳定的 `main`、`backup` 等实例 ID。不要让两个模块或网页线程共享同一可变连接。本模板不会自动切换主备链路。

**状态语义。** [模板](../products/starter/link_port.hpp) 把 `link.main` 设为可选。启动时给适配器 1 秒的打开预算，适配器须自行遵守截止时间；失败会执行清理，本次启动不自动重试。准备就绪后，每次仅读取被动快照，按本机单调时钟拒绝未来时间和超过 6 秒的旧观测；时间窗口是模板值，并非链路可用性承诺。运行时的 `age_ms` 是该次采样的年龄，不是端到端时延，也不是源设备的时间戳。慢链路须结合观测刷新周期调整判定。若产品要求链路为启动前提，请连同启动失败处理及业务依赖一起设计；不要用“已启动”代替“已联网”。

## 3. 需要自有参数时再声明

例如只给站点加一条可更改的文字备注。在**自己**的 `product.cpp` 中、`compose()` 返回前增加：

```cpp
Field note;
note.key = "link.main.note";
note.label = "站点备注";
note.type = "string";
note.default_value = "未填写";
note.max_bytes = 96;
note.hot = true;  // 纯文字；不改变网络、驱动或设备状态。
p.config.fields.push_back(note);
```

在**首次置备前**完成定义修改并重新编译，用新临时目录验证 `set --key link.main.note --value '机房一'`。别给已装机的库反复执行 `init`；升级要显式计划定义版本、迁移和回退。需要参数的可信模块可按值捕获 [ProductPorts](../app/product.hpp) 的 `ports.snapshot`，在运行回调里调用一次，使用同一份只读快照的 `values.at("link.main.note")` 与 `revision`。只把必要值传给设备层，不暴露整个快照。配置可出现在本机输出，不存密钥、证书、会话令牌或报文原文。

## 4. 一页项目设计卡（复制到自己的工程填写）

| 需要决定的事 | 项目填写 |
|---|---|
| 交付边界 | 产品 ID / 出厂名 / 谁提供设备身份 / 哪些功能明确不做：____ |
| 板卡条件 | BSP、CPU 与浮点 ABI、目标 sysroot、libc、持久目录、权限及 RAM / 闪存预算：____ |
| 链路来源 | 普通网络连接或终端状态源；只读／流式／数据报；实例 ID、是否必需、如何识别缺失：____ |
| 字段与权限 | 每项指标的单位、时效和授权范围；哪些字段允许热更新，哪些只能离线移植：____ |
| 字节与协议 | 最大单次长度、分帧与重组上限、无数据／部分完成／未知结果的语义：____ |
| 调度与退出 | 队列上限、背压策略、操作总期限、断连策略、资源所有者、停止与回收顺序：____ |
| 验收凭据 | 无设备测试和实机测试分列；记录命令、镜像版本、实际结果、未测项及恢复步骤：____ |

先运行 [端口内存测试](../tests/communication_tests.cpp) 和 [模板测试](../tests/starter.cpp)。再为自己的目录加入案例，至少覆盖“无设备、已知离线、过期、断开后恢复、队列满、程序退出”。这些检查不等于实测网络或卫星链路。交叉编译请按 [移植说明](Porting.md) 使用 [工具链模板](../cmake/linux-cross.cmake) 和**匹配目标板的开发 sysroot**，不要把主机库或一份裁剪过的运行时 rootfs 当作开发 SDK。无 Web 时不需要管理链路；本机回环演示与正式局域网部署是两个独立范围，后者未开放。
