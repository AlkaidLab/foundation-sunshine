# 串流窗口文件投递（Windows）

在 Panel 的同步设置中开启文件复制，允许拖入文件，选择配对设备和收件箱后保存。默认关闭，默认目录为当前用户下载文件夹中的 Foundation Inbox。客户端以普通权限运行，释放鼠标捕获后从资源管理器拖入普通文件。Ctrl+Alt+F8 查看明细或重试失败项，Ctrl+Alt+F9 取消。落点不决定保存位置。接收方不会自动打开文件或向应用发送粘贴操作。

## 设备接口

使用配对 HTTPS。每次操作都按客户端证书定位唯一活动串流。能力缺失、未授权、未开启剪贴板同步或本地接收端离线时，客户端不上传清单。

* GET /api/v1/file-drop/capability 返回 version、available、reason。可用时还返回 destinationLabel、maxFiles、maxFileBytes、maxBatchBytes 和两分钟有效的 sessionRef。
* POST /api/v1/file-drop/jobs 接收不超过 256 KiB、100 项的清单。成功返回 202。requestId 重试须使用完全相同的清单。接单后 sessionRef 消耗，当前会话保留终态十分钟。
* GET /api/v1/file-drop/jobs/{jobId} 返回 jobId、done 和 items。每项包含 index、state、bytesWritten、retryable，保存后附 finalName，失败时附 error。
* POST /api/v1/file-drop/jobs/{jobId}/cancel 取消未获提交许可的项目，返回相同的状态结构。已获许可的项等待改名结果。回执丢失时先在主机核对。

```json
{
  "version": 1,
  "sessionRef": "<capability sessionRef>",
  "requestId": "<unique per drop>",
  "offerId": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
  "files": [{"index": 0, "name": "照片.png", "size": 1024}]
}
```

## 本机接收端

POST /api/v1/file-drop/agent 需要本机 Panel 凭据和当前控制台会话的回环 TCP 连接。所有请求携带 agent 实例标识及 op。heartbeat 登记 enabled、devices、maxFileBytes 和 maxBatchBytes，租约八秒。claim 领取一项。后续消息带 jobId 和 index。pull 和 commit 使用 offset 确认已写入字节，saved 报告 finalName，failed 报告 error。

每个接收端同时处理一批。Core 根据清单和已确认偏移生成不超过 1 MiB 的定向 kind 5 请求，附加 purpose 值 drop。数据通过现有 /api/v1/file-transfer/chunk/{ticket} 返回，严格匹配长度。空文件直接请求提交。若保存回执丢失，Panel 使用原 agent、jobId、index 和核对文件身份后的 finalName 发送 recover。只允许原控制台用户在原串流内确认已获提交许可的项，不签发新票据。Core 重启或会话结束后无法确认时，Panel 保留记录，用户核对后可手动清除。断线后不续传，旧版客户端和主机仍可使用原有文件复制功能。
