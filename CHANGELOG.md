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
