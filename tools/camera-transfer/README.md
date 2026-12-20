# Sony 相机传图实验工具 (`tools/camera-transfer`)

Go 桌面协议验证工具：将 Sony 相机存储卡中已有静态照片复制到独立持久目录，再通过系统打开入口交给 RawLab Mac。不含产品内连接/选图 UI，不支持其他品牌或 FTP。正式产品中的 Android「从相机导入」与「联机拍摄」见 [RawLab Android](../../RawLabAndroid/README.md)（原独立原型 `android-connect/` 已退休清理）。

- **已实测基线**：`ILCE-7CM2 / 固件 2.00 / PC Remote / Wi-Fi / Access Authentication`（SSH 连接、列表、ARW 下载、去重、取消及 macOS 打开）。非通用兼容声明；HEIF 仅能列出。

## 构建与运行

需要 Go 1.26+（支持 macOS/Linux；自动打开 RawLab 仅 macOS）。worktree 开发时可将 `GOMODCACHE` 指向主工作区 `.cache/shared/sony-transfer-go`、`GOCACHE` 指向 `.cache/tmp/<task>/go-build`。

```bash
go build -o /tmp/rawlab-camera ./cmd/rawlab-camera
/tmp/rawlab-camera help
```

相机开启 PC 遥控并保持唤醒，将“访问认证信息”保存为 `chmod 600` 的私有 JSON（勿提交 Git 或传命令行参数）：

```json
{
  "user": "CAMERA_USER",
  "password": "CAMERA_PASSWORD",
  "fingerprint": "SHA256:CAMERA_DISPLAYED_FINGERPRINT"
}
```

```bash
# 1. 读取精确型号与固件
/tmp/rawlab-camera probe --experimental \
  --host 192.168.1.100 --transport ssh --credentials /private/path/camera.json

# 2. 列出并下载（--expect-size 可省略）
/tmp/rawlab-camera list --experimental \
  --host 192.168.1.100 --transport ssh --credentials /private/path/camera.json \
  --profile sony-pc-contents --model ILCE-7CM2 --firmware 2.00 --storage 1

/tmp/rawlab-camera download --experimental \
  --host 192.168.1.100 --transport ssh --credentials /private/path/camera.json \
  --profile sony-pc-contents --model ILCE-7CM2 --firmware 2.00 --storage 1 \
  --file-name DSC00001.ARW --expect-size 46280704
```

- 下载会重新枚举当前会话并要求文件名在选定存储内唯一，完成后复核对象元数据；不支持跨会话字节续传。
- stdout 输出 JSON，stderr 输出进度与错误；退出码：`0` 成功、`2` 参数错误、`130` `Ctrl-C` 取消（会删除部分文件）。

## 持久存储与打开

默认存储路径：macOS `~/Library/Application Support/RawLab/CameraImports`，Linux 用户配置目录下 `RawLab/CameraImports`（可用 `--store /absolute/path` 统一指定）。相同字节与格式自动复用 `source_id`；同名不同内容存至独立目录。

- `manifest.json`：客户端 GUID、源文件与最近传输记录。
- `files/<source_id>/<camera_filename>`：持久原件（不被编辑缓存清理，移动会改变编辑身份）。
- `.partial/` 与 `.lock`：未完成传输及跨进程写锁。

```bash
/tmp/rawlab-camera records
/tmp/rawlab-camera open --source SOURCE_ID --app '/Applications/RawLab Mac.app'
/tmp/rawlab-camera verify --source SOURCE_ID --reference '/Volumes/CARD/DCIM/100MSDCF/DSC00001.ARW'
```

相机断开后 `records` 与 `open` 仍可离线使用；`open_requested` 仅表示系统受理打开请求。用完请删除私有认证 JSON。

## 协议与边界

| Profile | 范围 | 状态 |
| :--- | :--- | :--- |
| `sony-pc-contents` | SSH 上 PTP/IP；Sony 会话握手与 `0x923B/0x923C/0x923D` 卡内命令 | α7C II 条件下实测通过 |
| `sony-standard-ptp` | 标准 PTP storage/object 枚举下载（可 `--transport plain`） | 仅合成测试通过 |

- `0x9201` 为有状态会话建立；不切换 `0x9212`，不提供拍摄/删除/格式化/属性设置。SSH 先验指纹再发密码，固定转发相机 `localhost:15740`，不回退明文。
- 仅接受显式私网、链路本地或回环 IP，不扫描网络；网络命令需 `--experimental`，list/download 需精确型号与固件匹配。默认上限 1 GiB / 10000 对象（可用 `--max-bytes`、`--max-assets`、`--timeout` 调整）。
- 文件落盘检查协议状态、transaction ID、完整数据阶段、长度及格式头（不等于完整 RAW 解码）；传输期间避免在相机端删改文件。

## 开发检查

```bash
go test -race ./...
go vet ./...
```

测试使用本机 TCP/SSH responder 与临时目录，无需连接相机。Hosted CI（`.github/workflows/ci.yml`）当前尚未执行本模块 Go 检查。设计与依赖声明见 [Sony Wi-Fi 传图设计](../../docs/design/camera-transfer/sony-wifi-design.md) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
