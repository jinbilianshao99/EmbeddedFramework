# 源码导读｜遇到一个问题，先看哪个文件？

本表列出随框架维护的实现、脚本、构建和测试文件；路径相对**源码根目录**。单击路径可打开文件。开发自己的工程时，除非决定扩展框架，通常只需要改 `products/<你的工程>/`。**先读入口再读实现**：例如“为什么我的字段没有显示”，先查产品注册与采样结果，再查页面，不要先改网页。

## 最短阅读路线

```text
创建项目     tools/new_project.py → products/<id>/product.cpp → compose()
声明与注册   app/application.cpp → Runtime::add() → runtime/contract.cpp
启动与取样   app/session.cpp → Runtime::start() → 模块 sample() → runtime/sample_batch.cpp
显示结果     已发布的状态快照 → app/report.cpp（本机）或 web/transport/query.cpp（按权限）
修改参数     app/maintenance.cpp 或 Web configuration.cpp → ConfigStore → 单写队列
保存与生效   校验并构造候选值 → 事务写入和回执 → 发布只读配置快照 → 下一次采样
```

以上是追踪数据的顺序，不是所有文件之间的编译依赖。**配置快照**回答“按什么参数运行”，**状态快照**回答“上一次采到了什么”，**回执**回答“那次修改是否已保存”。三者不要混用。

## A. 新项目与稳定接口

| 文件 | 什么时候打开 |
|---|---|
| [tools/new_project.py](../tools/new_project.py) | 创建产品。验证标识和标题，只从空模板复制明确的三个文件，不覆盖已有目录。 |
| [products/starter/CMakeLists.txt](../products/starter/CMakeLists.txt) | 为单个产品建立程序目标、追加本项目源文件和私有库。 |
| [products/starter/product.cpp](../products/starter/product.cpp) | 在新工程的副本里声明出厂信息、模块清单、实例和依赖；这是通常要改的第一个 C++ 文件。 |
| [products/starter/link_port.hpp](../products/starter/link_port.hpp) | 将链路状态投影为指标，区分未接入、等待、已知离线、关闭与过期；在此看资源由谁打开、何时关闭。 |
| [app/product.hpp](../app/product.hpp) | 查找产品交给框架的 `Product`，以及模块如何通过 `ProductPorts` 获取只读配置与日志入口。 |
| [sdk/communication.hpp](../sdk/communication.hpp) | 对接链路时查看 `Link` / `NoLink`、状态时效、流式与数据报的边界、返回值和关闭语义。 |
| [sdk/runtime.hpp](../sdk/runtime.hpp) | 声明模块时查看 `ModuleSpec`、`MetricDef`、`Reading`、权限范围、事件与运行时入口。 |
| [sdk/config.hpp](../sdk/config.hpp) | 新增参数时查看 `Field`、`ConfigSpec`、配置快照、读写权限、版本及离线迁移接口。 |

## B. 进程装配与运行

| 文件 | 单一职责 |
|---|---|
| [app/main.cpp](../app/main.cpp) | 进程入口。设置权限掩码、信号和错误出口；不在信号处理器中释放模块。 |
| [app/arguments.hpp](../app/arguments.hpp) | 将命令、必填项与选项组合解析为 `Arguments`，不访问设备或存储。 |
| [app/flow.hpp](../app/flow.hpp) | 声明下列流程的私有边界。不要让产品直接依赖这个头文件。 |
| [app/application.cpp](../app/application.cpp) | 组装产品、探针和配置服务，检查绑定、选择打开模式、确定对象存活时间并分派命令。 |
| [app/maintenance.cpp](../app/maintenance.cpp) | 输出初装结果，把离线 `set/reset` 转为配置请求；不自行写 SQL。 |
| [app/session.cpp](../app/session.cpp) | 管理 `status/run` 会话：先启动采集，再按需开放管理入口，按相反顺序退出。 |
| [app/report.cpp](../app/report.cpp) | 将本机可见状态、当前配置与增量日志转换为一帧 JSON，不可用作未过滤的 Web 响应。 |
| [runtime/ports.hpp](../runtime/ports.hpp) | 运行时内部端口：调度器、日志、模块契约校验、批次规范化。 |
| [runtime/contract.cpp](../runtime/contract.cpp) | 校验模块与指标 ID、依赖、类型、控件与本实例配置引用，判断查询范围。 |
| [runtime/runtime.cpp](../runtime/runtime.cpp) | 依赖排序、启动准备、采样任务合并、快照发布、过期判断、停止等待与逆序释放。 |
| [runtime/sample_batch.cpp](../runtime/sample_batch.cpp) | 校验采样结果条数和指标对应关系，规范值、范围、质量与原因；不管理线程。 |
| [adapters/linux/status.cpp](../adapters/linux/status.cpp) | 读 Linux 统计和指定卷空间；区分首次差值、字段不可用与真实的 0。 |
| [adapters/lsx/scheduler.cpp](../adapters/lsx/scheduler.cpp) | 用 liblsx 定时能力触发任务调度，退出时等待回调离开。 |
| [services/log.cpp](../services/log.cpp) | 将受控事件映射为脱敏日志，维护有界内存环、权限过滤、游标与缺口。 |

## C. 配置与 SQLite

| 文件 | 单一职责 |
|---|---|
| [services/config_rules.hpp](../services/config_rules.hpp) | 校验字段、默认值、步长、权限、原子组及预算，生成定义摘要；不执行数据库操作。 |
| [services/config_changes.hpp](../services/config_changes.hpp) | 规范化变更请求，核对基线与字段组，生成候选快照和差异。预览与提交复用此规则。 |
| [adapters/sqlite/config.cpp](../adapters/sqlite/config.cpp) | `ConfigStore` 的公共实现。协调打开、判权、验证、提交流程以及提交后的快照发布。 |
| [adapters/sqlite/state_directory.hpp](../adapters/sqlite/state_directory.hpp) | 状态目录权限、进程锁、暂存槽与活动清单发布；不能按时间猜测使用哪个库。 |
| [adapters/sqlite/local_store.hpp](../adapters/sqlite/local_store.hpp) | SQLite 连接、语句、参数绑定、事务回滚与一致性备份。 |
| [adapters/sqlite/pairs.hpp](../adapters/sqlite/pairs.hpp) | 初次建表、定义写入、清单与身份核验、装载快照；不是每次启动都重新置备。 |
| [adapters/sqlite/writer_queue.hpp](../adapters/sqlite/writer_queue.hpp) | 有界单写队列，串行处理提交和回执读取，不解释 SQL。 |
| [adapters/sqlite/commit_ledger.hpp](../adapters/sqlite/commit_ledger.hpp) | 查重与回执；在同一事务更新版本、覆盖和回执，不能提前声称运行已生效。 |
| [adapters/sqlite/migrations.hpp](../adapters/sqlite/migrations.hpp) | 停服时在独立副本做定义迁移或回退；不负责升级设备固件。 |

## D. 可裁剪的 Web 管理面

| 文件 | 单一职责 |
|---|---|
| [web/transport/http.hpp](../web/transport/http.hpp) | 应用层启动、停止 Web 服务的窄接口。 |
| [web/transport/detail.hpp](../web/transport/detail.hpp) | 实现内部共享的消息类型、访问与请求分派接口。 |
| [web/transport/server.cpp](../web/transport/server.cpp) | 本机回环监听、双向 TLS 校验、连接与工作线程、读写预算及回收。 |
| [web/transport/access.cpp](../web/transport/access.cpp) | 已认证的证书映射、权限版本、会话、访问频率和失效。 |
| [web/transport/api_contract.hpp](../web/transport/api_contract.hpp) | 定义请求路径、字段格式和分页规则，供预检与处理复用。 |
| [web/transport/api.cpp](../web/transport/api.cpp) | 固定静态资源核对、请求预检、路由选择和统一应答。 |
| [web/transport/query.cpp](../web/transport/query.cpp) | 按授权读取启动信息、能力、状态、日志，组织分页；不直接操作驱动。 |
| [web/transport/configuration.cpp](../web/transport/configuration.cpp) | 将配置查询、预览、提交和回执接到 `ConfigStore`，不复制业务规则。 |
| [web/ui/index.html](../web/ui/index.html) | 共用面板的 HTML 容器，无具体产品名和业务页面分支。 |
| [web/ui/app.js](../web/ui/app.js) | 同源请求、轮询、状态和配置控件、断线与授权变化处理。 |
| [web/ui/style.css](../web/ui/style.css) | 颜色、布局、不同屏宽与状态样式；隐藏按钮不能代替服务端授权。 |
| [tools/gen-demo-tls.sh](../tools/gen-demo-tls.sh) | 在新目录生成仅用于本机测试的短期证书和授权表，不用于现场置备。 |

## E. 构建与移植

| 文件 | 单一职责 |
|---|---|
| [CMakeLists.txt](../CMakeLists.txt) | 顶层选择产品、Web、测试模式及公共选项，包含各构建模块。 |
| [cmake/Dependencies.cmake](../cmake/Dependencies.cmake) | 校验并解开固定版本的依赖归档，选择随包或系统 SQLite。 |
| [cmake/Modules.cmake](../cmake/Modules.cmake) | 显式列出框架各翻译单元、依赖方向与可选 TLS、网页资源。 |
| [cmake/Products.cmake](../cmake/Products.cmake) | 将选定产品目录装配成独立的可执行目标，检查命名并安装。 |
| [cmake/Tests.cmake](../cmake/Tests.cmake) | 注册满足构建条件的本机测试和回环测试。 |
| [cmake/asset_hashes.hpp.in](../cmake/asset_hashes.hpp.in) | 静态页面对应的 SHA-256 模板，构建时生成实际头文件。 |
| [cmake/linux-cross.cmake](../cmake/linux-cross.cmake) | 将目标 CPU、编译器前缀、编译参数和 sysroot 传给交叉编译及 CMake 探测。 |

## F. 验证与故障定位

| 文件 | 对应检查 |
|---|---|
| [tests/tutorial_smoke.py](../tests/tutorial_smoke.py) | 从 [开发教程](DeveloperTutorial.md) 直接提取 C++ 片段，在临时项目内编译和核对读数。 |
| [tests/communication_tests.cpp](../tests/communication_tests.cpp) | 纯内存验证端口契约、边界、背压和关闭。 |
| [tests/starter.cpp](../tests/starter.cpp) | 未接入、已知离线、采样时效和资源释放。 |
| [tests/runtime_tests.cpp](../tests/runtime_tests.cpp) | 模块注册、依赖、生命周期、作用域、日志及系统采样。 |
| [tests/test_config.cpp](../tests/test_config.cpp) | 配置约束、单写线程、并发、旧回执、清单短读写、迁移和恢复。 |
| [tests/acceptance/support.py](../tests/acceptance/support.py) | 供入口测试共用的进程控制、断言和摘要工具。 |
| [tests/acceptance/headless.py](../tests/acceptance/headless.py) | 经命令行检查初装、持久化、无设备状态、互斥和退出。 |
| [tests/acceptance/second_product.py](../tests/acceptance/second_product.py) | 临时派生另一工程，核对原始公共输入未变，按需比较 Web 静态资源。 |
| [tests/acceptance/loopback.py](../tests/acceptance/loopback.py) | 严格证书校验和双向 TLS 回环的角色、预览、提交、回执、分页与重启。 |
| [tests/acceptance/web_profile.py](../tests/acceptance/web_profile.py) | 资源配对、访问范围和授权变化的演示行为。 |
| [tests/acceptance/two_tabs.py](../tests/acceptance/two_tabs.py) | 同一版本并发提交，检查一次生效、一次冲突及实际回执。 |
| [tests/acceptance/upgrade_smoke.py](../tests/acceptance/upgrade_smoke.py) | 在临时目录复验原版 0.2.0 / 0.3.0 到 0.3.1 空模板的同定义兼容，不操作现场数据。 |
| [tests/acceptance/framework_contract.py](../tests/acceptance/framework_contract.py) | 核对文件职责注释、明确禁止的直接引用和本清单；不等同于完整依赖分析。 |
| [tests/acceptance/elf_inventory.py](../tests/acceptance/elf_inventory.py) | 用 GNU readelf 读取 ELF 架构、解释器、直接依赖和版本，不运行目标程序。 |
| [tests/ui_browser.py](../tests/ui_browser.py) | 可选真实浏览器配合合成响应检查交互；不代替真实证书与实机。 |
| [tests/ui_contract.cjs](../tests/ui_contract.cjs) | 可选 jsdom 页面逻辑与合成接口契约测试。 |
| [tests/ui_mtls.cjs](../tests/ui_mtls.cjs) | 可选 jsdom 配合实际回环 TLS 服务测试。不是实际浏览器。 |

在**完整框架源码根目录**运行 `python3 -B tests/acceptance/framework_contract.py --with-map`，检查维护文件是否都有中文说明及导读条目。它不会展开第三方源码归档，也不要求用户派生项目跟随同一命名。依赖来源、版本与使用范围见 [vendor/README.md](../vendor/README.md)；上板前单独阅读 [移植说明](Porting.md)。
