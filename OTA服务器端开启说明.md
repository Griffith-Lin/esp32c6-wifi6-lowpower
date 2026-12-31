# OTA 服务器端开启说明（云端清单 + 分片下载）

OTA 升级流程：**设备拉取 OTA 清单 manifest.json → 按清单里的 url 用 HTTP Range 分片下载密文固件 → AES-128-CTR 解密 → CRC32 校验 → 写入空闲分区 → 重启切换**。

- 生产：清单与密文固件放**阿里云 OSS**（原生支持 Range，直接按分片下载）；
- 本地联调：放本机 `python -m http.server`（不支持 Range，固件自动回退成流式切片，见下文）。

## 一、准备固件与清单

在**项目根目录**准备一个 `ota/` 目录，放两个文件：`manifest.json` + 密文固件。

### 1. 取明文固件

```bash
idf.py build
# 明文固件就是 build/sample_project.bin
```

### 2. 生成 AES-128-CTR 密文

```bash
# key / iv 必须是 32 位十六进制（16 字节）
openssl enc -aes-128-ctr \
  -K 00112233445566778899aabbccddeeff \
  -iv 000102030405060708090a0b0c0d0e0f \
  -in build/sample_project.bin -out ota/app.bin.aes
```

### 3. 算明文固件的 CRC32（写进清单）

```bash
python -c "import zlib; print('%08x' % (zlib.crc32(open('build/sample_project.bin','rb').read()) & 0xffffffff))"
```

> ⚠ CRC32 算的是**解密后的明文**（设备也是解密后再累计 CRC32），不是密文。

### 4. 写 `ota/manifest.json`

```json
{
  "version": "1.2.0",
  "size": 1065424,
  "crc32": "1a2b3c4d",
  "url": "http://192.168.31.149:8000/ota/app.bin.aes",
  "aes_key": "00112233445566778899aabbccddeeff",
  "aes_iv": "000102030405060708090a0b0c0d0e0f",
  "chunk_size": 4096
}
```

| 字段 | 含义 |
|---|---|
| `version` | 版本号 |
| `size` | 明文固件字节数（= `build/sample_project.bin` 的大小） |
| `crc32` | 明文固件 CRC32（8 位十六进制） |
| `url` | 密文固件地址（阿里云 OSS 或本机 HTTP 服务器） |
| `aes_key` | AES-128 密钥（32 位十六进制，与 openssl `-K` 一致） |
| `aes_iv` | CTR 初始计数器块（32 位十六进制，与 openssl `-iv` 一致） |
| `chunk_size` | 分片大小（可选，默认 4096；必须是 16 的倍数） |

## 二、云端部署（阿里云 OSS）

1. 登录阿里云 OSS，上传 `ota/manifest.json` 和 `ota/app.bin.aes`（放同一路径下）。
2. 把 `components/ota/ota.c` 里的 `OTA_MANIFEST_URL` 改成 OSS 地址：

   ```c
   #define OTA_MANIFEST_URL "https://<bucket>.oss-cn-<region>.aliyuncs.com/ota/esp32c6/manifest.json"
   ```

   `manifest.json` 里的 `url` 也填 OSS 上 `app.bin.aes` 的地址。
3. Bucket 权限设「公共读」（或给 OSS 地址带签名参数）。
4. OSS 原生支持 `Range` 请求，设备走 **Range 分片**路径：每片单独请求、失败重试 3 次。

## 三、本地联调（python -m http.server）

在**项目根目录**（`G:\github\esp32c6-wifi6-lowpower`）执行：

```bash
python -m http.server 8000
```

- 服务器根目录 = 项目根目录，清单访问路径：`/ota/manifest.json`，固件：`/ota/app.bin.aes`。
- ⚠ `python -m http.server` **不支持 Range**（会忽略 Range 整包返回 200）。设备的 `ota_http_range_supported()` 探到后会自动回退成**单连接流式切片**，日志会打：
  `server has no Range support, fallback to stream slicing`
- 把 `ota.c` 的 `OTA_MANIFEST_URL` 改成 `http://<电脑IP>:8000/ota/manifest.json`，清单里 `url` 指向 `http://<电脑IP>:8000/ota/app.bin.aes`。

放行 Windows 防火墙（以**管理员身份**打开 PowerShell，执行一次即可）：

```powershell
netsh advfirewall firewall add rule name="OTA HTTP 8000" dir=in action=allow protocol=TCP localport=8000
```

验证：浏览器访问 `http://<电脑IP>:8000/ota/manifest.json`，能显示 JSON 即正常。

## 四、触发 OTA

ESP32 端长按 IO9 按键 **3 秒**（内部上拉，按下拉低），松手后触发 OTA 升级（4 状态消抖状态机判定，移植自 train1 的 `ProcessKey`）。

## 五、日志对照（成功路径）

```
I ota: Long press detected, starting OTA upgrade ...
I net: WiFi connected, IP: 192.168.31.42
I ota: Manifest downloaded (xxx bytes)
I ota: Manifest ok: version=1.2.0 size=1065424 crc32=1a2b3c4d chunk=4096
I ota: Writing to idle partition <ota_0> at offset 0x...
I ota: download mode: HTTP Range chunks (4096 bytes/chunk)      ← 阿里云 OSS；本地 http.server 会显示 fallback
I ota: chunk ok: 4096/1065424 bytes (0%)
...
I ota: chunk ok: 1065424/1065424 bytes (100%)
I ota: crc32 ok: 1a2b3c4d
I ota: OTA success, rebooting into new firmware ...
--- 重启后 ---
I boot: Loaded app from partition at offset 0x...             ← 从另一个 OTA 分区启动，A/B 切换成功
```

失败时日志会打出原因（manifest 下载失败 / manifest 字段非法 / 分片下载失败 / crc32 不一致 / esp_ota_end failed），
随后 `esp_ota_abort()` 丢弃半截镜像、断网返回，**不影响低功耗主线**。

---

### 常见问题

| 现象 | 原因 | 处理 |
|------|------|------|
| 本机能访问、ESP32 连不上（`select() timeout`） | 公用网络防火墙拦截 | 执行第三节的 `netsh` 放行命令 |
| 换网络后连不上 | 电脑 IP 变了 | 重查 IP，更新 `ota.c` 的 `OTA_MANIFEST_URL` 与 manifest 里的 `url` |
| 404 | 服务器启动目录不对 / 清单路径不对 | 必须在项目根目录启动；确认 `ota/manifest.json` 存在 |
| `manifest: invalid crc32 / aes_key` | 清单字段格式不对 | crc32 8 位十六进制；key/iv 32 位十六进制；size 为数字 |
| `crc32 mismatch` | 清单 CRC32 与明文不符 / key、iv 不对 | 用明文重算 CRC32；核对 openssl 的 `-K`/`-iv` 与清单一致 |
| `chunk @xxx: HTTP status=200`（Range 模式下） | 服务器不支持 Range 却走了 Range 分支 | 一般不会出现（已自动探测回退）；如出现确认 URL 指向的是否为同一文件 |
