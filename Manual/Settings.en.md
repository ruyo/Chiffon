# Settings

[日本語](Settings.md) | English

This page lists only the commonly used settings.

## Structure

Create one deformer asset per character. Add as many "swings" (skirt, hair, and so on) to it as you need.

When a vertex belongs to several swings, the one higher in the list takes priority.

## Create a swing from the model

1. In **Swings**, choose **Add → Select on Model**. Left-drag across the visible strands or parts. Each touched part selects its connected vertices within the same material. Click for one part or Shift-drag to add to the selection.
2. Cyan vertices are available. Orange vertices already belong to an enabled swing. Use **Select all of the same material** to include disconnected parts, or turn on **Exclude with brush** and drag to trim the part under the cursor.
3. Choose **Create from Selection** to add one card and open **Pin**. To take over the overlapping area, check **Give the new swing priority**. Press Esc or **Cancel** before creating to return to the previous view.

Partial selections use vertex indices from the displayed LOD. Choose whole material slots when simulating multiple LODs.

## Grab cloth in the preview

**Grab Cloth** is on by default. In the **With Cloth** preview, left-drag a movable part of the cloth. The surrounding cloth continues to simulate while you hold it. Release the mouse button to let go.

While holding the cloth, scroll up to widen the grab or down to narrow it. The default radius of 0 cm grabs a single point. You can also enter a value in **Radius (cm)**. A hint appears beside the cursor on your first grab in the project. The radius briefly appears there when you scroll.

## Preview wind

In Model view with With Cloth enabled, turn on **Wind** beside Play. Wind speed rises and falls over a few seconds around the selected speed, initially 3 m/s. Use the dropdown to change the speed or direction. The presets use mesh +X as forward and +Y as right. Choose **Drag direction in preview**, then left-drag the arrow on the model and release to set an intermediate direction. The arrow points downstream and appears only while adjusting wind. **One gust** adds a one-second pulse, even when steady wind is off.

**Character → Overall Wind Multiplier** scales every swing. **Motion → Wind Response** scales the selected swing. Both default to 1 and multiply together. Set the overall multiplier to 0 to suppress wind while keeping individual responses. Both multipliers are saved in the asset. Preview speed and direction last for the current editor session.

At runtime, call **Get Mesh Deformer Instance** on the skeletal mesh component, cast to **ChiffonDeformerInstance**, and pass a world-space velocity in m/s to **Set Wind Velocity**. A zero vector stops the wind.

## Mask

The mask sets how freely each vertex moves, from 0 to 1.

- 0: pinned (follows the skin)
- 1: swings freely

Build it by stacking layers such as height, distance from bones, and hand painting.

## Motion (per swing)

| Setting | Default | Effect |
| --- | ---: | --- |
| Max Swing Distance | 50 cm | How far it may move from the skinned position |
| Stretch Stiffness | 1.0 | Higher values stretch less |
| Allowed Stretch | 0 | 0.05 allows up to 5% stretch |
| Bend Stiffness | 1.0 | Higher values fold less. Standard mode only |
| Shape Stiffness | 0.6 | Higher values keep the original shape more |
| Skin Position Stiffness | 0 | Higher values follow the animation more closely |
| Damping | 0.2 | Higher values settle faster |
| Gravity | 0 | Use a negative Z to pull downward |
| Movement Inertia | 1.0 | How much it lags behind character movement. 0 = no lag |
| Reduction | On | Reduces the number of simulated vertices |
| Method | Collapse Edges | Choose Collapse Edges or Remesh |
| Simulation Reduction | 25 % | Target share of simulated vertices to remove |

## Collision (per swing)

| Setting | Default | Effect |
| --- | ---: | --- |
| Collide With Physics Asset | On | Collides with capsules and spheres |
| Thickness | 0.5 cm | Gap kept from collision surfaces |
| Self Collision | On | Collides with itself. Standard mode only |
| Self Collision in Lightweight Mode | Off | Also collides with itself in Lightweight Mode |
| Collide With Groups | None | Collides with other swings. Standard mode only |

## Solver (whole character)

| Setting | Default | Effect |
| --- | ---: | --- |
| Lightweight Mode | On | Skips bend constraints and some collisions to reduce cost |
| Substeps | 2 | Higher values are more stable but cost more |
| Iterations | 2 | Higher values are stiffer but cost more |
| Teleport Distance | 100 cm | Resets the cloth when the character moves farther than this in one frame |
