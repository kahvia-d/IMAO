# 库街区扩展的渠道与桌面桥接

浏览器按扩展 ID 区分来源。安装相同名称的扩展并不保证桌面桥接允许连接。核对浏览器实际显示的 ID，再检查桌面端的桥接注册。

- Chrome · [Chrome 应用商店](https://chromewebstore.google.com/detail/imao-%E5%BA%93%E8%A1%97%E5%8C%BA%E8%BF%9B%E5%BA%A6%E5%90%8C%E6%AD%A5/elhbnijeefmmmempajadehknbckaopge)，ID `elhbnijeefmmmempajadehknbckaopge`。
- Edge · [Edge 加载项商店](https://microsoftedge.microsoft.com/addons/detail/ohmikfaeobbffhlhoocklplniobcfdbg)，ID `ohmikfaeobbffhlhoocklplniobcfdbg`。
- 仓库手动加载版使用 manifest 中的 Edge 公钥，因此 ID 与 Edge 相同，不与 Chrome 商店相同。

## 连接与权限

- 扩展在库街区鸣潮大地图页面读取当前登录身份，通过浏览器原生消息与本机 IMao 通信。可访问范围、数据保留和删除方式见[隐私说明](../KuroMapSyncPrivacy.md)。
- 桌面端的 `KuroNativeBridgeHost` 需允许对应渠道的来源。旧安装可以使用设置中的“注册/修复浏览器桥接”。出现已连接却无法同步时，检查[记录本和账号绑定](../research/LocalAccounts_20260926.md)。
- 分别在商店版和手动版核对连接与预览。确认目标账号和记录本，再检查同步方向。共享截图前移除账号与登录信息。

## 工程检查

[扩展源文件](../../BrowserExtensions/KuroMapSync)与[发布工作流](../../.github/workflows/browser-extension-publish.yml)决定包内容。通道变更后运行[桥接来源检查](../../scripts/Test-KuroBridgeOrigins.ps1)，同时核对浏览器权限、实际请求和公开隐私说明。安装方式见[扩展安装](../KuroMapSyncInstall.md)。
