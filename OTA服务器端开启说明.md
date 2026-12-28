# OTA 服务器端开启说明（精简版）

本地 HTTP 服务器用于给 ESP32-C6 提供固件下载。三步即可：**启动 → 放行防火墙 → 验证**。

## 一、启动服务器

在**项目根目录**（`G:\github\esp32c6-wifi6-lowpower`）执行：

```bash
python -m http.server 8000
```

- 服务器以项目根目录为网站根目录，因此固件的访问路径是 `build/sample_project.bin`。
- 保持该窗口运行，不要关闭。

## 二、放行 Windows 防火墙（关键）

每次电脑连接新网络（路由器/手机热点），Windows 都会自动开启「公用网络」防火墙，拦截外部设备对 8000 端口的访问，表现为「本机能访问、ESP32 连不上」。

以**管理员身份**打开 PowerShell，执行一次即可（规则持久有效）：

```powershell
netsh advfirewall firewall add rule name="OTA HTTP 8000" dir=in action=allow protocol=TCP localport=8000
```

## 三、验证

1. 查电脑真实 IP：`ipconfig`，认准「无线局域网适配器 WLAN」的 IPv4（注意有 VMware/Hyper-V 虚拟网卡干扰判断）。

   无线局域网适配器 WLAN:

      连接特定的 DNS 后缀 . . . . . . . :
      本地链接 IPv6 地址. . . . . . . . : fe80::be58:5d54:8cc7:d9%16
      IPv4 地址 . . . . . . . . . . . . : **192.168.31.150**  **这个**
      子网掩码  . . . . . . . . . . . . : 255.255.255.0
      默认网关. . . . . . . . . . . . . : 192.168.31.1

2. 确认固件 URL 与 `components/ota/ota.c` 中的 `OTA_FIRMWARE_URL` 一致，当前为：
   ```
   http://192.168.31.149:8000/build/sample_project.bin
   ```

3. 浏览器访问该 URL，返回 200 且文件约 1MB 即正常。

## 四、触发 OTA

ESP32 端长按 IO9 按键 **3 秒**（内部上拉、按下拉低），松手后触发 OTA 升级。

---

### 常见问题

| 现象 | 原因 | 处理 |
|------|------|------|
| 本机能访问、ESP32 连不上（`select() timeout`） | 公用网络防火墙拦截 | 执行第二步的 `netsh` 放行命令 |
| 换网络后连不上 | 电脑 IP 变了 | 重查 IP，更新 `ota.c` 里的 URL 并重新编译烧录 |
| 404 | 服务器启动目录不对 | 必须在项目根目录启动 |
