# MHGURecomp Multiplayer Visual Sync

**MHGURecomp 联机表现同步插件**（Forge 2.0，AArch32 NRO）
Forge 插件显示名：`MHGURecomp Multiplayer Visual Sync`；mod 文件夹：`MHGURecomp-Multiplayer-Visual-Sync`。

让联机队友也能看到你本地 mod 驱动的动作/姿态/武器位置/坐骑/随从表现，而不需要把 mod 逻辑改写成联机协议。

> 仓库地址：https://github.com/XDfield/MHGURecomp-Multiplayer-Visual-Sync
>
> 演示视频（Bilibili）：[BV1SwSJzjECe](https://www.bilibili.com/video/BV1SwSJzjECe)
>
## 功能

- **武器/人物动作镜像**：把本地猎人的最终动作和 9 个部件（含武器）骨骼按 kind 映射同步到观察端，适配自定义太刀动作（如 EROS）等 mod。
- **坐骑镜像**：捕获本地玩家绘制阶段额外绘制的坐骑模型（模型名、根矩阵、骨骼、部件隐藏掩码），观察端创建代理模型并绘制；支持 `SEIKRET_DEV` 坐骑跟随/骑乘/跳跃/藤蔓等姿态。
- **随从镜像**：同步坐骑后座/随从 actor 的根变换与骨骼矩阵，避免骑乘时远端随从闪现。
- **道具效果时机同步**：针对 Rise Mobile Medicine 的加速/延迟结算，在发送方真正调用道具效果分发时广播事件，观察端重放一次，修正喝药生效时机。
- **通用 MSYNC 通道**：通过游戏虚拟局域网 UDP 广播（端口 `47350`，`mod_id=8`），不依赖外部服务器。

## 环境要求

- 支持 Forge 2.0 插件加载的 MHGURecomp（0.21.4 / 0.21.4.1 实测；官方 Windows x64 包与 Linux aarch64 fork 均可用）
- MHGU 1.4.0 游戏数据（`data/exefs` build ID `FB08F1D20FD1204F`、`data/romfs`）
- **所有联机玩家必须安装相同的 mod 及其资源**，并保持相同的 `mods/load_order.txt` 顺序（否则资源/动作索引对不上）
- 仅做表现同步；不修改伤害、命中、怪物血量、任务归属等游戏逻辑

## 安装

下载玩家安装包
[`MHGURecomp-Multiplayer-Visual-Sync_v0.1.0.zip`](https://github.com/XDfield/MHGURecomp-Multiplayer-Visual-Sync/raw/main/release/MHGURecomp-Multiplayer-Visual-Sync_v0.1.0.zip)
（或从 [Releases](https://github.com/XDfield/MHGURecomp-Multiplayer-Visual-Sync/releases) 下载），将其中的 `MHGURecomp-Multiplayer-Visual-Sync` 文件夹放进游戏目录的 `mods`。
插件路径应为：

```
mods/MHGURecomp-Multiplayer-Visual-Sync/romfs/nativeNX/plugins/mhgu_multiplayer_visual_sync.nro
```

并在 `mods/load_order.txt` 末尾或适当位置加入：

```
MHGURecomp-Multiplayer-Visual-Sync
```

也可以单独下载/使用 `release/mhgu_multiplayer_visual_sync.nro` 手动放到上述插件路径。

> 建议放在提供自定义动作的 mod 之后（例如 `MHGU_MHR_LS_EROS`、`Rise ChargeBlade`、`SEIKRET_DEV`、`Rise Mobile Medicine` 等之后；实际只要本插件加载即可，但放最后可避免被其他插件覆盖）。
> 如果之前装过旧测试目录 `ModSync_Mirror`，请删除旧目录和 `load_order.txt` 里的旧行，避免重复加载。

## 已测试场景

- 两端分别为 Windows x64 官方 MHGURecomp 0.21.4 与 Linux aarch64 fork 0.21.4.1
- 同任务联机：
  - 自定义太刀动作与武器位置同步
  - Rise Mobile Medicine 喝药动作、生效时机同步
  - SEIKRET_DEV 坐骑模型/姿态同步
  - 骑乘随从（Palico）姿态同步
- 当前发布 NRO 哈希：`3b82b704e7e2796903c1f75ebf00cf1241a693009b578253056052b0a9f4fa1c`

## 已知限制

- 需要所有玩家使用同一套 mod 资源；不同 mod 组合可能无法正确镜像。
- 硬编码 MHGU 1.4.0 / MHGURecomp 0.21.4.x 的运行时地址；更新 Recomp 版本前请先验证 hook 地址。
- 只同步表现层：不同步伤害/命中判定/怪物状态/物品消耗权威。
- 未做 VFX/粒子同步（例如刀光特效由本地 mod 各自播放）。
- 主要按 2 人联机实测；3~4 人、异常网络/丢包、部分特殊外观尚未充分覆盖。
- 协议未做认证/加密，仅用于互相信任的同 mod 联机环境。

## 从源码构建

需要 Python 3 与 `arm-none-eabi-gcc` / `arm-none-eabi-ld`（可用 `ARM_CC` / `ARM_LD` 环境变量指定），以及 Python 包 `pyelftools`。

```sh
python3 mirror/build_mirror.py
```

产物：`mirror/mhgu_multiplayer_visual_sync.nro`（`forge_onLoad/forge_onInit/forge_onUpdate` 入口）。

## 协议

`modsync_proto.h` / `modsync_game.h` 定义了 MSYNC 基础层；`mirror/mirror.c` 使用以下消息类型：

| kind | 内容 |
|---|---|
| 1 | 玩家主状态（motion/frame/speed/action/position/heading/target） |
| 3 | 猎人 9 部件骨骼矩阵（按 kind map，含根矩阵） |
| 4 | 道具效果生效事件（itemfx，事件序号去重） |
| 5 | 额外模型实例（坐骑等：模型名/依赖、根矩阵、掩码、骨骼） |
| 6 | 随从 actor（根变换 + 骨骼矩阵，按模型签名匹配） |

## 许可

MIT License，详见 [LICENSE](LICENSE)。
