# Chiffon - GPU Cloth for UnrealEngine

[日本語](README.md) | English

A GPU cloth simulation plugin for UnrealEngine. It moves the clothes and hair of skinned meshes. Soft bodies also let you move soft parts such as arms and the chest.

<picture>
  <source srcset="Images/demo.webp" type="image/webp">
  <img src="Images/demo.gif" alt="Left: no simulation, right: Chiffon">
</picture>

Paint which parts are pinned (blue) and which swing freely (red). Presets give you a starting point.

![Left: jacket, right: hair](Images/pin.png)

Cloth collides with the capsules and spheres of a PhysicsAsset.

![Collision with a PhysicsAsset. Left: jacket, right: hair](Images/physics.png)

A soft body builds thickness inward from the skin surface and jiggles while preserving its volume. Use it for arms, the chest, or thick garments. The body and clothes can also push against each other. See [Arms, chest and thick garments](Manual/Settings.en.md#arms-chest-and-thick-garments) for details.

Model: [Dragonewt Cyanos (ドラゴニュート・シアノス)](https://booth.pm/ja/items/3224415) by rokota<br>
Rights to the model shown in the images belong to its creator. It is not covered by the MIT License.

## Differences from UE's built-in cloth (Chaos Cloth)

- **Chiffon:** super easy to set up, and it just sways well enough. It sways softly while keeping its original shape (standard, gravity-driven cloth motion is also possible). Besides cloth, soft bodies move soft parts such as arms and the chest, in the same asset. Runs on the GPU
- **Chaos Cloth:** lets you author realistic cloth in detail. Runs on the CPU

## Just try it

Just leave it to an AI agent (Claude Code, Codex, etc.).

```
Install https://github.com/ruyo/Chiffon and https://github.com/ruyo/VRM4U, import a model, and set up its cloth motion with Chiffon.
```

## Installation

1. Install Unreal Engine 5.8.4 or 5.9.0. For a prebuilt Win64 installation, download the ZIP for your engine version from [Releases](https://github.com/ruyo/Chiffon/releases) and place the extracted `Chiffon` folder in your project’s `Plugins` directory.
2. Ask an AI agent to install Chiffon in your project

```
Install https://github.com/ruyo/Chiffon
```

VRM4U is not required, but it lets you use VRM models to set up a test environment easily. To use it, ask an AI agent to install it in your project.

```
Install https://github.com/ruyo/VRM4U
```

## Usage (with an AI agent)

1. Ask an AI agent to install Epic's official [UnrealEngine Skill](https://github.com/EpicGames/unreal-engine-skills-for-claude-code-plugin).
    Give it the URL, and most agents will take care of the rest.
2. Enable the MCP plugins (Unreal MCP and All Toolsets) in your project's plugin settings
3. Prepare a VRM file and ask an AI agent to import it (give the full path)
4. Ask an AI agent to set up the cloth motion with Chiffon
5. Done

```
Import D:\VRM\MyAvatar.vrm and set up the skirt and hair motion with Chiffon.
```

## Usage (manual)

1. Right-click a skeletal mesh and choose a swing type (such as Skirt) from Create → Chiffon Cloth. For arms or the chest, choose Soft Body → New Soft Body
2. When asked whether to set it on the mesh, choose Yes
3. In the editor that opens, select a swing in the list on the left and go through the four tabs on the right
    - Range: what moves
    - Pin: what stays fixed
    - Motion: how it moves
    - Collision: what it collides with
4. Add swings with Add at the top left, and repeat step 3 for each part that should move
5. Save, and you are done

## Performance

Cloth is simulated in the background with Async Compute, between the bones being finalized and the cloth being drawn. It runs in parallel with other rendering work, so its cost tends to be hidden (with the default settings).

Reference: a garment with 10,000 vertices (the default reduction simulates 6,952 of them)

| | Lightweight Mode (default) | Standard mode |
| --- | ---: | ---: |
| GPU time | about 0.4 ms | about 1.1 ms |
| Bend constraints | No | Yes |
| Self collision | No | Yes |

- Specs: GeForce RTX 4070 Ti / Core i7-13700K / Windows 11 / UnrealEngine 5.8.4 / D3D12
- Conditions: one character walking, 60 Hz, default settings

## More information

- [Settings](Manual/Settings.en.md)
- [Soft body settings](Manual/Settings.en.md#arms-chest-and-thick-garments)
- [How it works](Manual/HowItWorks.en.md)

## Development

This plugin is developed using AI coding agents.

## License

[MIT](LICENSE)
