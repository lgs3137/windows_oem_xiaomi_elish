# elish QcTrEE8250

小米平板 5 Pro Wi-Fi，Windows 11 ARM64。ACPI/QCOM2576 由 QcTrEE 接管。正式包从固定高通原件生成主机可用性兼容映像，SYS 和 CAT 均由项目测试证书签名。

## 组成和绑定

| 项目 | 内容 |
| --- | --- |
| 设备匹配 | `ACPI\VEN_QCOM&DEV_2576&SUBSYS_MTP08250`，服务 `QcTrEE`，PnP 按需加载 `StartType=3` |
| 依赖 | WindowsTrustedRT、WindowsTrustedRTProxy、fastfat。PassThrough 保留 RPMB 依赖 |
| 子设备 | PassThrough `AE865C08-4A07-404D-BE51-D9A0465E23E5`，MemSharing `EB3C7242-1B1A-4D51-AB55-F268F018F860` |
| 源文件 | vendor/、reference.json、verify.py 校验原件及 PE 节。原件 SHA-256 为 e069be7deb5d0b978638e04d462ffd5ec6f93ed29a477e4cb75e78c24d293cc4；compat/ 保存可重建的主机修正，发布包含 host-compatibility.json |
| 发布 | `Platform/QCDX/TrEE` 下的 ElishTree8250.inf、CAT 和 SYS。未安装其他安全应用、五个 MBN 或全局 WPP 自动记录项。未验收 HDCP、PlayReady 和受保护视频 |

## 构建、安装和验收

从仓库根目录执行。全量和 `-Qcdx` 构建包含 TrEE。单独构建时沿用 QCDX 清单指定的签名证书，验证两份目录成员。正式发布默认使用最新 elish UEFI，不再按 DSDT 哈希或 UFS 依赖表阻止安装。WinPE 按 `Platform/driver-order.txt` 离线注入，在首次登录安装显示驱动前确认服务状态。已有系统可分阶段升级。

```powershell
# 工作机
.\build-all.ps1 -TrEEOnly
# 平板，以管理员运行。保留 Platform 下的 QCDX（含 TrEE）、Scripts 相对路径
.\install-all.ps1 -Qcdx TrEE
# 重启后
.\install-all.ps1 -Qcdx TestTrEE
.\install-all.ps1 -Qcdx Switch
# 再次重启后运行图形和视频测试
```

`TestTrEE` 同时验证包、当前绑定 INF、SYS、服务状态、两个子节点和四个实时接口。`Test-ElishTrEE.ps1 -RequireCore` 输出 JSON，便于区分空驱动、已安装但未加载的驱动和可用接口。`Switch` 用于已安装 QCDX 的系统。首次安装和测试参见 [QCDX 指南](../../elish-qcdx/QCDX.md)。

上述接口检查不验证 InitializeTzOs 是否执行完毕，也不验证 RPMB 监听器是否注册。2027-01-01 指纹联调确认原始 SYS 查询缺失的 qcom.tz.tpm 后提前退出，导致原生 RPMB 通知注册工作项未提交，尽管两个子设备和接口均可用。详见[原始版本证据](../../../others/elish/windows/20270101-tree-service-observation/README.md#启动依赖复核)。当前正式构建包含下述兼容修正；仍不能单凭接口检查宣称真实指纹授权或 Hello 验收通过。
