# 公牛充电桩 ESPHome BLE 节点

把一块 **ESP32 系列开发板**刷成 ESPHome 节点，放在充电桩旁边，通过 BLE 直接读取公牛交流充电桩的
实时数据（电压 / 电流 / 功率 / 电量 / 温度 / CP 控制导引状态），再交给 Home Assistant 展示。

> 本项目逆向自公牛官方 App **MosHome**（公牛智能居家）的 BLE 协议，属于非官方的第三方接入。
> 与公牛（BULL）官方无任何关联，仅供个人学习与研究使用。

**实测设备**：公牛 **D3-B32EC** 交流充电桩（7kW / 32A 单相，4m 箱装，pid=354，BLE 走 SigMesh 协议）。

**配套项目**：密钥获取与自动下发由 HA 集成完成 →
[hass-iotbull](https://github.com/15158193831/hass-iotbull)

---

## 一、原理

桩的 BLE 数据用 **AES-128-CBC** 加密，会话密钥（16B key + 16B IV）不在空中传输，
必须通过公牛云端用「手机号 + 短信验证码」登录后换出来（`confirmRandom` → `confirmDevice`）。

本节点不做云端交互，只负责：

1. 用已持有的 key/IV 与桩完成 BLE 握手；
2. 解密桩回传的属性帧，解析成传感器；
3. 通过 ESPHome native API 暴露给 HA；
4. 额外暴露两个 action，让 HA 可以在换账号/换桩后**远程下发新密钥**，无需重新烧录。

```
[HA 集成]  手机号+验证码 → token → confirmRandom ─┐
                                                  ├─ 本节点用 random 握手 → cipher
           confirmDevice(random,cipher) → key ←──┘
                                  ↓ esphome action: bull_set_key
[本节点]   用新 key 解密 BLE 属性帧 → 传感器实体 → HA
```

密钥由节点写入 **NVS** 持久化，重启/重刷固件都不会丢（HA 只在密钥变化时下发一次）。

## 二、硬件

任意支持 BLE 的 ESP32 系列开发板均可：**ESP32 / C3 / C5 / C6 / S3** 等。
本仓库示例 YAML 使用 `esp32-c3-devkitm-1`，换板只需改 `esp32:` 段：

```yaml
esp32:
  board: esp32-c3-devkitm-1   # 换成你的板型
  framework:
    type: esp-idf
```

组件代码（`components/bull_charger/`）与板型无关，原样复用。

## 三、安装

### 1. 准备 secrets

```bash
cp secrets.yaml.example secrets.yaml
```

填写 `secrets.yaml`：

| 键 | 说明 |
|---|---|
| `wifi_ssid` / `wifi_password` | 2.4G WiFi（ESP32 不支持 5G） |
| `fallback_ap_password` | 配网热点密码，至少 8 位 |
| `charger_mac` | 充电桩的 BLE MAC（可用 BLE 扫描 App 查，或从 MosHome/云端设备列表取） |

`secrets.yaml` 已在 `.gitignore` 中，不会被提交。

### 2. 编译烧录

```bash
esphome run bull-c3.yaml
```

首次用 USB 烧录，之后可 OTA。

### 3. 注入密钥（二选一）

**方式 A（推荐）**：部署 [hass-iotbull](https://github.com/15158193831/hass-iotbull) HA 集成，
手机号 + 验证码登录后自动换出 key 并调用 `bull_set_key` 下发到本节点。

**方式 B（无 HA）**：用 HA 仓库里的 `tools/bull_fetch.py` 在电脑旁取 key，
然后调用节点 action（开发者工具 → 动作 → `esphome.bull_c3_bull_set_key`）：

```yaml
action: esphome.bull_c3_bull_set_key
data:
  key_hex: "<32 位 hex>"
  iv: "<16 位 ASCII>"
```

也可以把 key/IV 直接填进 `components/bull_charger/bull_charger.h` 的
`key_[]` / `iv_[]` 默认值后重烧（仓库内默认为全 0 占位，不含任何真实密钥）。

## 四、实体

| 实体 | 单位 | 来源 | 说明 |
|---|---|---|---|
| `Charger Voltage` | V | 0x0209 | 电压 |
| `Charger Current` | A | 0x0209 | 电流 |
| `Charger Power` | kW | 0x0209 | 功率 |
| `Charger Energy` | kWh | 0x0209 | 本次充电电量 |
| `Charging Time` | s | 0x0209 | 本次充电时长 |
| `Charger MB Temp` | °C | 0x0209 | 主板温度 |
| `Charger Slot Temp` | °C | 0x0209 | 插槽温度 |
| `Charger Gun Temp` | °C | 0x0209 | 枪头温度 |
| `Supply Capability` | A | 0x0300 idx17 | CP 占空比换算的供电能力（53.3% × 0.6 ≈ 32A） |
| `Plug Status` | — | 0x0300 idx6 | `unplugged`(12V) / `plugged`(9V) / `charging`(6V) |
| `Charger Status` | — | 握手 | `ok` / `connected` / 错误态 |
| `Auth Cipher` | — | 握手 | 桩回传的 cipher（用于换取 key） |
| `Attr Probe` | — | 按需 | 任意属性原始明文（调试用） |

### 可调用的 action

| action | 参数 | 用途 |
|---|---|---|
| `bull_set_key` | `key_hex`, `iv` | 下发新密钥并写入 NVS |
| `bull_get_cipher` | `random` | 用指定 random 与桩握手，返回 cipher |
| `bull_read_attr` | `attr` | 读取任意属性号，结果从 `Attr Probe` 输出 |

## 五、协议要点（供二次开发）

| 属性 | 方向 | 内容 |
|---|---|---|
| `0x0209` | 读 | `uint32 充电时长 + 7×float32`：电压、电流、功率、电量、主板温度、插槽温度、枪温 |
| `0x0300` | 读 | 故障检测快照，19×float32：A/B/C 相电压电流、CP 电压、接线温度、主板/枪温、二极管/短路/接地电压、CP 占空比 |
| `0x0300` idx18 | 读 | 不是纯浮点：byte1 = 继电器状态（1=闭合），byte0 疑似漏电状态 |
| `0x01` | 推送 | 实时推送帧，格式同 `0x0209` |

读帧结构：`41 D0 12 07 00 00 <attr_lo> <attr_hi> ...`（请求），
响应 `41 [D3|D1] 12 07 <tid> <attr_lo> <attr_hi> <payload>`，payload 为 AES-128-CBC 密文。

CP 电压与 IEC 61851 状态机对应：**12V = 未插枪（State A）/ 9V = 插枪未就绪（State B）/ 6V = 充电中（State C）**，
占空比按 `I = duty × 0.6`（≤85% 段）换算为最大供电电流。

## 六、已知问题（重要）

### 1. BLE 单连接冲突：节点连上后官方 App 连不上桩

桩端 BLE **只支持单连接**。本节点保持连接期间，MosHome App 无法连接桩（搜索/连接失败），
**只有断开节点电源**（释放 BLE 连接）后 App 才能恢复。

缓解：需要用 App 做配置/检测/固件升级时，先给节点断电，操作完再上电（会自动重连并沿用 NVS 里的 key）。

### 2. 无感充电随连接者变化：节点连着就等于"即插即充"

桩的无感启动充电**只认当前 BLE 连接方**。节点长期连接时，插枪即充的判定挂在节点头上——
表现为"只要节点连着桩，插枪就自动开始充电"，此时 App 侧的无感授权被绕过。

缓解：若不希望插枪自动充电，需要节点在非读取窗口主动断开 BLE（该行为**尚未实现**，属于后续计划）。

> 两者根源相同：桩 BLE 单连接 + 无感充电只认当前连接方。
> 后续计划加入"读取窗口外主动断开 BLE"的调度，把连接让给 App 并避免意外自动充电。

### 3. 桩闲时可能不响应加密读

部分闲时状态下桩对加密读请求无响应（握手正常但无 `0x03` 回包），属桩端行为，与 key 无关。
节点每 `update_interval`（默认 30s）重试，恢复响应后数据会自动更新。

## 七、安全

- **只读**：本节点不发送任何启动充电 / 修改配置的命令。
- 仓库内**不含任何真实密钥**：`key_[]` / `iv_[]` 默认为全 0 占位，`secrets.yaml` 被 gitignore。
- 日志只打印 key 前 4 字节，密钥不落盘到明文日志。
- 仅限读取自己合法持有的设备。

## 八、License

MIT
