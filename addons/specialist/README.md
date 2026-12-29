# Specialist (Never End ver.) Addon

`specialist` Addon 组件默认自动绑定到 **插槽 3（`Ctrl+3`）**，支持在自由漫游（含边跑/走/跳）、附近 NPC 联动（`Ctrl+9`）及剧情过场中使用。

## 资产说明

- `stand.dat`：由 `mmd_Specialist_motion.vmd` 通过 [`tools/vmd_to_vian.py`](../../tools/vmd_to_vian.py) 转换的 VIAN v4 骨骼动画（30 FPS，4,162 帧 / 138.733s，57 骨轨，移除慢速舞台位移漂移以保持贴合角色碰撞体与无缝循环）。
- `loop.wav`：`music001.wav`（48 kHz 16-bit 立体声，裁齐至 138.733s 与动作严丝合缝同步循环）。
- `icon.png`：组件预览图标（256×256 PNG）。

## 版权与署名 / Credits

- Original Animation & Music: **Atlus** (*Persona 4: Dancing All Night* — *Specialist*)
- MMD Motion Convert: **MrPolarBear**
- Facials, IK motion & Camera: **Seto**
- 非商业粉丝模组用途（Non-commercial fan mod use only；非 R-18，不用于诋毁任何个人或公司）。
