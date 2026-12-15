# 0.3.1：修复严格证书校验和状态显示

从 0.3.0 升级，保留 `/api/v1`、既有 SDK、数据库格式、命令行参数和默认无 Web 的空模板。**无需重新初始化设备。** 如果你已派生产品，先看下面两项手工核对。

1. **复制过模板的项目**：生成器不会覆盖 `products/<你的工程>/`。如果沿用 0.3.0 的 `link_port.hpp`，把已有实现与[新版模板](products/starter/link_port.hpp)对照。在 `online()` 判断观测时间之前，先处理 `status.state == State::closed`，返回 `{id, {}, "unavailable", "not_available", revision}`。未接入、等待首样本、确认离线仍是三个不同状态。不要用整个新模板覆盖自己的业务代码。
2. **启用过 Web 演示的项目**：从新目录重新编译程序，使用同一包的 `web/ui`。旧证书不随程序升级。若严格校验报告 `Missing Authority Key Identifier`，请按[验收说明](docs/Acceptance.md)另建演示证书目录，服务、角色清单及客户端证书配套切换。不改配置库、不关闭验证、不把演示 CA 加入系统全局信任库。

| 审查条目 | 修改 | 验收入口 |
|---|---|---|
| 1 | 显式加入 CA 和叶证书的 SKI、叶证书的 AKI。服务端校验回环地址，客户端继续使用独立身份。 | [回环脚本](tests/acceptance/loopback.py)、[权限与资源验收](tests/acceptance/web_profile.py) |
| 2 | 将 IP 校验放入签发链校验参数；按同一时间点核对证书起止时间，解析失败拒绝。 | [TLS 实现](web/transport/server.cpp)、严格校验 |
| 3 | 数值／64 位计数的提示线与进度独立展示。目标允许正半单位小数，先在整数域安全比较计数。 | [前端契约](tests/ui_contract.cjs) |
| 4 | 关闭后的链路不再报告“等待首次采样”。 | [模板端口](tests/starter.cpp) |
| 5 | 每个实例首次获得有效批次时发出 DataReady；先前等待或故障不会吞掉通知。 | [运行时](tests/runtime_tests.cpp) |
| 6 | 旧回执引用升级时移除或改名的键，返回定义冲突；仍以当前授权为准，不重写现场值。 | [配置](tests/test_config.cpp) |
| 7a | 未获板级准入的可选模块在加入依赖递归栈之前退出。 | 运行时 |
| 7b | 状态或能力分页失效时重新核对身份，丢弃半批数据并重读一次。不会自动重发写请求。 | 前端契约 |
| 7c | 按有界窗口读取 TLS 请求头，保留头大小上限与绝对截止时间。 | 双向 TLS 回环 |
| 7d | 清单读写处理系统调用中断及分段完成，不以一次系统调用代表整份文件成功。 | 配置 |

**上游警告**：原报告在 GCC 16.2.1 下记录一条 SQLite 3.48.0 的 `-Wdiscarded-qualifiers`。保留已固定的上游源码包及摘要，不通过全局关闭警告或改动依赖来隐藏它。若开发环境将所有第三方警告升级为错误，先区分 C 和 C++ 编译目标，单独审核 SQLite 版本；此条不是已修复的框架警告。

---

# 0.3.0：把改动留在自己的产品里

面向已有 0.2.0 的嵌入式 Linux 项目。这次整理的是开发框架，不是网络协议栈或设备驱动，不新增默认业务、真实通信流量或生产监听入口。

## 从哪里读变化

| 想解决的问题 | 主要入口 | 不应放进去的内容 |
|---|---|---|
| 程序如何开始，哪些对象必须先销毁？ | [主入口](app/main.cpp)、[组合根](app/application.cpp)、[运行会话](app/session.cpp) | 设备协议和驱动实现 |
| 为什么改配置不需要启动网页或连接设备？ | [停服维护](app/maintenance.cpp)、[快照报告](app/report.cpp) | 跨线程直接操作数据库 |
| 采样异常、批次不完整怎么办？ | [采样结果校验](runtime/sample_batch.cpp)、[模块运行](runtime/runtime.cpp) | 温度、业务阈值等特定策略 |
| 如何避免不同线程和请求混写配置？ | [写入排队](adapters/sqlite/writer_queue.hpp)、[操作回执](adapters/sqlite/commit_ledger.hpp) | 传感器轮询和网络收发 |
| 管理面如何区分授权、读取和变更？ | [访问控制](web/transport/access.cpp)、[读取](web/transport/query.cpp)、[配置请求](web/transport/configuration.cpp) | 依据产品名切换处理逻辑 |
| 如何给新工程增加源文件？ | [产品目录规则](products/starter/CMakeLists.txt)、[产品选择](cmake/Products.cmake) | 在顶层为每个产品复制一套公共构建规则 |

本次将自有库的源文件改为[显式清单](cmake/Modules.cmake)，不再自动收录临时放入源码目录的 `.cpp`。新建工程只需要改 `products/<id>/CMakeLists.txt`，调用 `target_sources(${product_target} PRIVATE my_driver.cpp)`，不必修改公共模块清单。新增**框架自身**的翻译单元才需要同步更新公共清单。

## 已有项目如何使用

1. 保留 0.2.0 源码、原构建参数、原程序和配套网页。停止正在使用设备目录的进程，使用经过确认的一致性备份，保留原程序和配置的可恢复配对。演练只用受控副本，不能在活动库上试验。
2. 将自己的产品目录移入新版的 `products/`。不要覆盖新模板，不重新生成同名工程。若旧工程直接改了公共代码，先按[文件职责](docs/SourceMap.md)逐项移植到产品目录，不能假定自动合并。
3. 使用新的构建目录，并按 [README](README.md) 传入现有项目的 `-DEMBFW_PRODUCTS=<id>`。不要复用旧构建缓存、旧静态库或旧版网页。开发机可用 `--help` 核对版本。
4. 核对原产品 ID、设备 ID、账户、定义摘要和部署配对标签。对测试副本先执行 `status`，核对项目名、字段值和修订；不接受旧库时先核实不一致的原因，**不要删除库或重新 init**。
5. 若定义、版本、单位、类型或现场身份有变化，另做[配置迁移与恢复演练](docs/Storage.md)。本次保留的 `skeleton-0.2.0` 是未改变存储配对关系的开发模板兼容标签，不是软件版本、ABI 兼容承诺或镜像签名。生产应用必须有自己经过审核的配对策略。

既有公开头文件路径、CLI 命令和 `/api/v1` 前缀保留。空模板默认 `NoLink`，未接入的链路返回 `null` 而非 `false`。完整目录见[源码导读](docs/SourceMap.md)，脚本与环境限制见[验收说明](docs/Acceptance.md)。
