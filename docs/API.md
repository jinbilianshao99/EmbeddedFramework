# 回环演示 Web 接口 v1

仅限显式启用的开发组合、127.0.0.1 和双向 TLS。浏览器通过个人证书认证，不存在口令表单。主机名只接受 `127.0.0.1:PORT`；浏览器 URL 为 `https://127.0.0.1:PORT/`。下列 JSON 片段表示字段形状，不要求字段顺序；路由均以 `/api/v1` 开头。不使用 Cookie、localStorage、CORS 或 URL 令牌。

所有成功 JSON 均为平面对象，除下表字段外都有 `ok:true, trace:string, boot_id:string, auth_version:string, session:string`。版本、序号、标识和大整数均为字符串。错误为 `{ok:false, code, message, hint, field, trace}`；401/403 或会话/启动变化时丢弃旧缓存和在途响应，重新 bootstrap。409 提示版本冲突并重新读取当前状态；422 字段错误；413 请求过大；429 限流；503 不可用。连接中断、握手失败或响应缺失不等于提交失败，先查回执再核验当前值。

|方法和相对路径|字段|
|---|---|
|GET /bootstrap|`api_version:"1.0", product_id, device_id, display_name, role:"observer"/"maintainer"/"admin", can_read_config:bool, can_preview:bool, can_commit:bool, writable:bool, reason:string, csrf:string, expires_in_s:数字, capability_version:string, base:{generation,digest,revision}, demo:true`。观察者不返回 base。|
|GET /capabilities|`capability_version,items:[{id,module,label,description,state,reason,metrics:[{id,label,type,unit,widget,precision,threshold_key,goal_key,trend,interval_ms,stale_ms}]}],next_cursor`|
|GET /status|`healthy:bool, uptime_ms:数字, capability_version, items:[{id,module,value,quality,reason,unit,type,age_ms,sample_revision,config_revision}],next_cursor`。无读数为 null。|
|GET /logs|`items:[{seq,level,module,message,uptime_ms}],next_cursor,gap:bool,dropped:数字或null`。游标用于下一次增量读取，切换过滤时清空。|
|GET /config|`base, persisted_revision, runtime_revision, items:[{key,type,label,unit,description,min,max,step,value,default,overridden:bool,writable:bool,previewable:bool}],next_cursor`|
|POST /config/validate|`request_id, base, changed:bool, changes:[{key,before,after,overridden}]`。无副作用。|
|POST /config/commit|`request_id, operation_id, result, committed_revision, runtime_revision, base, changed:bool, replayed:bool`。result=applied/no_change/pending，对应已生效/无变化/已保存待核对；重放的 committed_revision 不等于当前版本。|
|GET /receipts/{request_id}?generation=...|同 commit。查无记录 404，结果未知；不能自动重试。旧回执涉及迁移时删除或改名的键，当前仍有权限时返回 409；若已撤权则仍拒绝。|

GET capabilities/status/config/logs 均支持 `?limit=1..50&cursor=...`，默认 50；除日志外 next_cursor 为空字符串即结束。状态与日志支持 `module`（完整实例），日志另支持 `level`。分页时保留筛选条件。日志轮询每次只读一页。配置分页检查 base；能力和状态分页均检查 capability_version。即使第一页未提供 cursor，接口在抓取快照时发现版本变化也可返回 409 cursor_reset。共用面板只对这类只读任务整批重读一次，不能拼接不同版本。观察者不读配置；维护员只可读和预览；管理员还需启动时显式开启写入，且只对发布的热参数生效。

POST 仅接受同源，须携带 `Origin: https://127.0.0.1:PORT`（浏览器自动添加）、`Content-Type: application/json` 和 `X-CSRF-Token: <bootstrap.csrf>`。预览和提交使用相同请求 ID、基线和操作。请求 ID 请用 crypto.randomUUID()。例：

```json
{"request_id":"60fb6827-6c4d-4be0-8108-e3a870357d33","base":{"generation":"...","digest":"...","revision":"1"},"changes":[{"key":"project.display_name","op":"set","value":"通信开发台"}]}
```

set 值仅接受声明的 JSON 类型，reset 不允许 value；不传产品 ID、操作者或数据库表名。总长 16 KiB，最多 32 个不同键。相同 request_id 不得配不同内容。

如果旧回执涉及已删除或改名的键，且旧定义与当前定义不一致，查询或重放可能返回 `409 STALE_BASE`。先重新读取配置并人工核对当前值，不能将冲突当作未提交而自动重发。原操作者无权再读的回执不返回详情。

## 在开发机上试用（无需公网）

以下示例使用 [验收清单中的 Web 模板构建命令](Acceptance.md)，从源码根目录执行。若你已按根目录 README 构建了自己的项目，请将下面的 BIN 改为 ./build/my_link_web/my_link。用同一台 Linux 开发机运行服务和客户端。证书目录和数据目录都必须是新的、本人独占的目录；不要放入版本控制或产品包。

```sh
# 终端 1：设置为你的 Web 构建目录，例：
BIN=./build/web/starter
DEMO="$(mktemp -d)"
printf '第二个终端使用 DEMO=%s\n' "$DEMO"
sh tools/gen-demo-tls.sh "$DEMO/tls"
"$BIN" init --state "$DEMO/state" --device demo001
# 先确认电脑的系统日期正确，再启动。默认不允许通过网页修改。
"$BIN" run --state "$DEMO/state" --device demo001 \
  --web-demo 8443 --trust-demo-clock --tls-dir "$DEMO/tls" --ui-dir ./web/ui
```

程序在前台运行，持续输出开发机状态和未绑定的链路占位。另开终端，把第一条命令的路径换成刚才打印的实际值：

```sh
DEMO=/tmp/换成刚才显示的目录
TLS="$DEMO/tls"
curl --fail --silent --show-error --noproxy '*' --cacert "$TLS/ca.crt" \
  --cert "$TLS/observer.crt" --key "$TLS/observer.key" \
  https://127.0.0.1:8443/api/v1/status
```

预期：返回 `ok:true` 和 `items` 数组，开机时有的指标要等第二次采样。返回证书错误时不要加 `-k`，检查主机时间、证书路径和 URL 中的 IP。如需管理配置，在终端 1 按 Ctrl+C 停服，不再 init；重复 **run 命令** 并在末尾追加 `--allow-demo-write`。观察者仍然不能修改。需要预览请用 `maintainer` 证书；演示修改用 `admin`。

### 在浏览器打开

只在**可销毁且有独立证书库**的测试浏览器配置中导入演示证书。不要把演示 CA 安装为系统全局信任根，不要关闭证书校验。若浏览器仅支持系统全局安装，请使用前面的 curl 和自动测试。

1. 在第二个终端打包**一个**角色的个人证书。以下命令交互提示设置导出密码，避免将密码留在命令行。只浏览时可把 admin 均换成 observer。
   ```sh
   umask 077
   openssl pkcs12 -export -inkey "$TLS/admin.key" -in "$TLS/admin.crt" \
     -certfile "$TLS/ca.crt" -out "$TLS/admin.p12"
   ```
2. 在独立测试证书库中将 `ca.crt` 作为网站验证用测试根，导入个人证书 `admin.p12`，输入上一步设置的导出密码。切勿导入或传出服务器私钥。
3. 访问 `https://127.0.0.1:8443/`，若浏览器提示则选刚才导入的个人证书。页面应出现项目名、开发模式标记、系统读数和角色。不要使用 localhost、板卡 IP、网络转发或静态文件双击打开页面。
4. 编辑项目名，先预览，再确认保存；刷新或停服后执行 status 验证持久化。若浏览器显示结果未知，不要重复提交，先核对回执和当前值。
5. 测试完成后停止程序，销毁独立测试配置并清理演示目录。脚本新建随机测试根，签发的个人证书与服务器证书有效期 3 天，正常完成后移除签发私钥。过期后创建全新演示证书目录，再按新根重新配置，不能用旧根混配。

### 权限和更新语义

- 只支持 TLS 1.3 和 HTTP/1.1。对端必须提供本地 CA 签发的有效客户端证书，还要匹配 `acl.txt` 的 SHA-256 指纹。服务端证书也必须验证通过且地址为 `127.0.0.1`。严格校验用的 SKI 与 AKI 由本版脚本显式生成；旧证书无法自动补入扩展，换证方法见[验收说明](Acceptance.md)。启动检查 TLS 目录及四个输入文件（ca.crt、server.crt、server.key、acl.txt）均由运行账户独占；推荐目录 0700，文件 0600，路径由可信启动环境提供。
- `acl.txt` 每行依次为“证书 DER 的小写 SHA-256、稳定用户 ID、角色”，用空格分隔。每个指纹及用户 ID 各自唯一，最多 32 人，角色只有 observer、maintainer 和 admin。观察者可追加第四列，用逗号分隔允许的实例，例如在 observer 行末加 ` system.main` 后只能看系统实例。缺省时允许查看本模板全部实例的状态和脱敏日志。观察者的 bootstrap 不含 base，能力中不发配置绑定。维护员和管理员可读当前产品全部已发布的配置；首版不支持按字段分别给不同管理员授权。三类角色均可见产品显示名。
- 每次请求重新核对权限文件，提交时串行核对。任何被检测到的文件变化或不可读都会使所有会话失效，恢复原文件也不能解锁，须停服核实后重启；**不支持通过改文件即时精确撤销正在执行的操作**。已承诺的提交不会因浏览器断开而撤销。人员变更、证书更换或角色调整请先停服，再受控更改并重新启动。
- 每个请求使用新连接。会话由启动、证书和权限版本绑定，bootstrap 的防伪令牌有效期不超过 600 秒，重复 bootstrap 可更新令牌。日志序号按模块独立计数，记录标识是启动 ID + 模块 + 序号。诊断时只提供错误码和追踪号，不发令牌、证书私钥或原始请求正文。

### 已实施的开发限制与未验证边界

- 只允许 4 个工作连接和 8 个应用层等待项；系统还有独立 TCP 队列。握手、读完整请求、写响应各用 5 秒单调时钟总期限，不是单次读超时；握手预算含应用队列等待。会话连接关闭时不复用 HTTP 流。授权后、读取请求头前有共享速率预算，起始 64 次，持续每秒补充 16 次；过载可遇 429 或连接断开。锁竞争及文件系统同步不等同网络收发时限。
- HTTP 头含请求行总长 8 KiB、最多 64 个字段。只处理固定长度的同源 JSON，禁止流式分块和压缩正文；应用读取正文之前验证路由、角色、来源和防伪令牌。解析前限长，SAX 校验嵌套深度 8、重复键、容器/标量/键合计最多 400、单字符串最多 2048 字节。首版数值只支持整数和半单位步进，不接受指数写法。JSON 页最多 50 项、编码后最多 64 KiB；静态资源按固定文件名和构建摘要校验，每份上限 256 KiB。
- 当前实现是**开发框架的回环验证入口**，不是生产 Web 发布：没有管理网卡绑定、远端 TLS 接入、可信时钟硬件验证、现场换证服务、整机限额或板级连续运行承诺。不能把 `--trust-demo-clock` 当作时钟可靠的证明。也未验证现实设备的瞬时掉电、证书撤销基础设施、慢介质、浏览器全兼容或资源耗尽下的行为。未完成相应实机验收时保留无 Web 构建。
