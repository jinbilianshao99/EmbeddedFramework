# 如何验证这个骨架适合二次开发

以下均从源码根目录运行。建议使用普通用户和新的构建目录。测试使用一次性目录，不操作已有的设备数据。无驱动时预期看到 `link.main.online` 的值为 `null`，质量为 `unavailable`，原因为 `missing`；不应把未接入当作在线、掉线或 0%。

## 先看源码是否齐全

下列命令在完整的发布包中执行，不要求先编译；`-B` 避免在源码目录写入 Python 字节码。不要在已经删减了 Web 目录或文档的板卡镜像里跑它。

```sh
python3 -B tests/acceptance/framework_contract.py --with-map
```

脚本会核对自有代码、构建脚本、页面和测试的文件开头是否有中文说明，并检查 [源码导读](SourceMap.md) 是否列出了相应路径。它只检查开头 12 行注释或 Python 模块文档串中标为“功能：”或“职责：”的说明，检查首行中文说明是否重复，并核对直接的 `#include` 关系，不推断注释是否完全准确，也不取代代码审查。第三方归档、用户另行派生的项目以及外部构建目录不在扫描范围。新的产品应依赖 SDK，而不是让 SDK 依赖某个产品的实现。删去 `--with-map` 可以不检查导读路径。

## 第一步：不打开网页就能运行

需要 Linux、C/C++17 工具链、CMake 3.18+、Make 或 Ninja。Python 3.8+ 是开发机集成测试的工具，不是运行时依赖。

```sh
cmake -S . -B build/plain -DBUILD_TESTING=ON -DEMBFW_WEB=OFF
cmake --build build/plain --parallel 2
(cd build/plain && ctest -N && ctest --output-on-failure)
python3 -B tests/acceptance/headless.py build/plain/starter
```

最后一条重复运行 CLI 验收，方便单看输出。标准模板原样运行时，检查 `ctest -N` 是否列出了以下 5 项。若没有 Python，对应集成测试不会注册；不可仅凭“零失败”判定通过。

| 测试 | 核对内容 |
|---|---|
| `runtime` | 模块依赖、生命周期、日志、Linux 状态、采样合并及数据隔离 |
| `config` | SQLite 首次置备、快照、版本、回执、迁移与恢复 |
| `communication` | 本地内存中的链路接口约定，不访问远端设备 |
| `starter_ports` | 未接入、离线、在线、观测超时和多实例的区别 |
| `headless` | 显式初始化、跨进程重启、名称覆盖与复位、无效输入拒绝、运行时独占、库不完整时拒绝重建 |

`headless.py` 还会在两个采样时刻检查被测进程的文件描述符，核对无活动套接字。若有 GNU readelf，会检查无 Web 可执行文件是否直接依赖动态 OpenSSL。只读副本使用普通文件权限，并不等同只读挂载。输出中的 `NOT RUN` 表示当前条件不足，不应计为通过。描述符快照不是抓包或完整系统调用跟踪。

## 第二步：验证复制模板不改公共层

```sh
python3 -B tests/acceptance/second_product.py --jobs 2
```

测试在临时副本编译原始 `starter`（不复制 `web/`），冻结构建输入，再用 `tools/new_project.py` 将该目录复制成 `products/my_link/` 并修改项目 ID 与默认名称。这是临时验收样本，不是附赠的业务项目。脚本先检查同名重复生成不会覆盖已有文件，再重新选择构建目标，核对所有原有输入的 SHA-256，验证两个项目都能打开自己的 SQLite 状态目录，又拒绝对方的状态。看到 `PASS unchanged frozen inputs` 且整个脚本正常退出才算通过。

项目自己的测试请与产品代码一起维护。普通模板校验假设 `starter` 仍是空白模板；它不会替你验证新增的驱动、协议、状态和权限。

## 第三步（可选）：本机管理面

额外需要 OpenSSL 3.0 或更高版本的开发文件、`openssl` 命令和带 SSL 支持的 Python。只访问 `127.0.0.1`；脚本使用临时 CA 与双向 TLS，不修改系统信任库，不使用生产身份。

```sh
cmake -S . -B build/web -DEMBFW_WEB=ON -DBUILD_TESTING=ON
cmake --build build/web --parallel 2
(cd build/web && ctest -N && ctest --output-on-failure)
python3 -B tests/acceptance/two_tabs.py build/web/starter tools/gen-demo-tls.sh web/ui
python3 -B tests/acceptance/second_product.py --web --jobs 2
```

- 此时 CTest 应多出 `loopback` 和 `web_profile`，分别检验默认只读、分角色预览和写入、旧版本冲突、回执、提交后重启，以及静态资源版本、外部会话游标和授权变更。此处两个 Python 专项脚本不包含在 CTest 数量中。
- `two_tabs.py` 用两个客户端提交同一基线的不同项目名，共 8 组。每组应只更新一次、只出现一个有效回执，另一项返回 409 冲突。最后核对重启后的结果。这不是浏览器自动化。
- `second_product.py --web` 在两个项目中各自执行 HTTPS 验收，并比较实际返回的 HTML、CSS、JS 与源码摘要。这只表示共用资源一致，不等于已核验真实浏览器的显示效果。

### 只重跑报告中失败的两项

用普通用户在源码根目录运行。建议把下面的版本输出与失败测试一起保留，特别是滚动发行版：运行 `openssl` 命令的库和 Python 加载的库不一定相同。

```sh
c++ --version | head -n 1
openssl version
python3 -c 'import ssl, sys; print(sys.version); print(ssl.OPENSSL_VERSION)'
(cd build/web && ctest -N && ctest -R '^(loopback|web_profile)$' --output-on-failure)
```

应看到两项通过而非零项。若没有注册，确认 CMake 使用了可用的 Python 和 openssl 命令，且产品列表含 `starter`。换环境后请新建构建目录；需要指定解释器时在配置命令加 `-DPython3_EXECUTABLE="$(command -v python3)"`。演示证书由这两项测试在一次性目录中自行生成，因此手工更新证书只适用于自己启动的演示，不会改变 CTest 使用的证书。

### 旧演示换证，不改 SQLite 状态

遇到 `Missing Authority Key Identifier`，先确认使用的是本版脚本。停止旧演示，创建全新的短期测试身份。下列命令只生成并检查证书，不访问已有状态或系统信任库。

```sh
DEMO_KEYS=$(mktemp -d)
TLS="$DEMO_KEYS/pki"
sh tools/gen-demo-tls.sh "$TLS"
openssl verify -x509_strict -purpose sslserver -verify_ip 127.0.0.1 \
  -CAfile "$TLS/ca.crt" "$TLS/server.crt"
openssl verify -x509_strict -purpose sslclient -CAfile "$TLS/ca.crt" \
  "$TLS/observer.crt" "$TLS/maintainer.crt" "$TLS/admin.crt"
```

预期 4 张叶证书分别返回 `OK`。启动演示时用 `--tls-dir "$TLS"` 配合原状态目录和新构建的 `web/ui`。客户端同步更换 CA、个人证书和对应私钥；浏览器只在隔离测试配置内导入。不要混用旧 CA 与新证书、覆盖现有目录或关闭校验。请勿把密钥、授权文件和原始请求发到故障报告里。若仍失败，检查证书有效期、主机时间及 127.0.0.1 地址。

前端逻辑验收与以上 CTest 分开。可按 [面板使用说明](UI.md) 准备独立的 jsdom 环境，运行 `node tests/ui_contract.cjs`；没有 jsdom 时记为未测，不能算作前端通过。依赖仅用于测试，不要求板端安装。

## 第四步（可选）：验证 0.3.0 旧库延续使用

只在同一 Linux 开发机、同一普通用户下运行。把 **原版** 0.3.0 解压到 0.3.1 的同级目录；使用两个独立构建目录，不能拿同一个新程序充当旧版。以下假定已完成第一步，并且当前目录是 0.3.1 的源码根目录。

```sh
cmake -S ../EmbeddedFramework-0.3.0 -B build/old03 -DBUILD_TESTING=OFF -DEMBFW_WEB=OFF
cmake --build build/old03 --parallel 2
python3 -B tests/acceptance/upgrade_smoke.py build/old03/starter build/plain/starter
```

如果第三步也已通过，可在命令末尾再加 `--web build/web/starter`，单独核对回环双向 TLS 下展示的名称与修订号。不会传入已有状态目录，也不会给演示 Web 开写权限。第一次由旧程序初始化一次性目录，保存一个中文现场名称后退出。新程序接手时不能重复初始化，不能改变旧文件内容；同值更新不能改变修订号，修改和复位则各增加一次。

仍需检查 0.2.0 时，对原版独立构建，在命令中用相应旧程序替换 `build/old03/starter`。脚本会通过帮助信息核对新旧版本。这里验证的是空骨架的同一定义，不是所有项目都可无条件升级。0.3.1 的软件版本与内置配置配对标识不同，仍使用 `skeleton-0.2.0` 以保留相同定义。若改了产品 ID、出厂定义或配对要求，应先保留完整旧包和数据备份，按 [存储说明](Storage.md) 规划迁移，不能直接编辑活动库或改清单跳过校验。

## 上板前另列结果

先在开发机读取目标文件元数据；这条命令不执行被检查的二进制：

```sh
python3 -B tests/acceptance/elf_inventory.py build/plain/starter
```

把路径换成交叉编译结果，对照 BSP 检查 CPU、浮点 ABI、加载器、运行库和版本标签。请另记：板卡和镜像版本、链路/终端适配器版本、运行账户、存储和时钟、资源上限、实际测量、未测项。文件检查不表示实机可用。

实际驱动的阻塞与关闭、真实通信链路的可用性和确认语义、介质满与掉电恢复、现场证书、真实浏览器和持续负载都需在授权的目标环境分别验收。不需要网页的产品应保持 Web 关闭。主机内存测试、回环 TLS 和仿真结果不能替代这些验收。
