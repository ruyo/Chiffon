# Chiffon（シフォン）- GPU Cloth for UnrealEngine

日本語 | [English](README.en.md)

UnrealEngineでGPUクロスシミュレーションするプラグイン。スキンメッシュの服や髪を揺らします。ソフトボディで腕や胸などの柔らかい部位も動かせます。

<picture>
  <source srcset="Images/demo.webp" type="image/webp">
  <img src="Images/demo.gif" alt="左：揺れなし　右：Chiffon">
</picture>

固定する部分（青）と自由に揺れる部分（赤）を、塗り分けて設定します。プリセットで下地を作れます。

![左：ジャケット　右：髪](Images/pin.png)

PhysicsAssetのカプセルや球と衝突できます。

![PhysicsAssetとの衝突　左：ジャケット　右：髪](Images/physics.png)

ソフトボディでは、肌の表面から内側へ厚みを作り、体積を保ちながら弾むように揺らします。腕・胸のほか、厚みのある衣装にも使えます。体と衣服を押し合わせることもできます。詳しくは[腕・胸・厚みのある衣装を動かす](Manual/Settings.md#腕胸厚みのある衣装を動かす)を参照してください。

使用モデル: [ドラゴニュート・シアノス](https://booth.pm/ja/items/3224415)（rokota）<br>
画像に写るモデルの権利は作者に帰属し、MITライセンスの対象外です。

## UE標準の布（Chaos Cloth）との違い

- **Chiffon:** とにかく手軽に設定できて、適当に揺れてくれる。元の形を保ちながらふわっと揺れる（標準的な、重力の効いた揺れもできる）。布に加えて、ソフトボディで腕や胸などの柔らかい部位も同じアセットで揺らせる。GPUで計算
- **Chaos Cloth:** リアルな布をしっかり作り込める。CPUで計算

## とにかく使ってみる

AIエージェント（Claude Code、Codexなど）に丸投げしてください。

```
https://github.com/ruyo/Chiffon と https://github.com/ruyo/VRM4U 導入して、モデルをインポート、Chiffonで揺れを設定して
```

## 導入方法

1. Unreal Engine 5.8.4 または 5.9.0 をインストールする。Win64 のビルド済み版は [Releases](https://github.com/ruyo/Chiffon/releases) からエンジンに合う ZIP を選び、展開した `Chiffon` フォルダをプロジェクトの `Plugins` に配置する
2. AIエージェントに依頼して、対象プロジェクトに導入してもらう

```
https://github.com/ruyo/Chiffon 導入して
```

VRM4Uは必須ではありませんが、導入すればVRMモデルを利用してお手軽に検証環境を作れます。使う場合は、AIエージェントに依頼して、対象プロジェクトに導入してもらいます。

```
https://github.com/ruyo/VRM4U 導入して
```

## 利用方法（AIエージェント利用）

1. Epic公式の[UnrealEngineのSkill](https://github.com/EpicGames/unreal-engine-skills-for-claude-code-plugin)を、AIエージェントに依頼して、導入してもらう。
    アドレスを渡せば、多くのエージェントでいい感じにしてくれます。
2. プロジェクトのプラグイン設定で、MCPプラグイン（Unreal MCP と All Toolsets）を有効にする
3. VRMファイルを用意し、AIエージェントに依頼して、インポートしてもらう（フルパスを伝える）
4. AIエージェントに依頼して、Chiffonで揺れを設定してもらう
5. 完了

```
D:\VRM\MyAvatar.vrm をインポートして、Chiffonでスカートと髪の揺れを設定して。
```

## 利用方法（手動）

1. スケルタルメッシュを右クリックし、Create → Chiffon Cloth から揺れの種類（スカートなど）を選ぶ。腕や胸を動かすときは Soft Body → New Soft Body を選ぶ
2. メッシュに設定するか聞かれるので「はい」を選ぶ
3. 開いたエディタで、左の一覧から揺れの部位を選び、右の4つのタブを順に設定する
    - Range: 揺らす範囲
    - Pin: 固定する部分
    - Motion: 揺れ方
    - Collision: 衝突
4. 左上のAddで部位を追加し、揺らす部位の数だけ3を繰り返す
5. 保存して完了

## 負荷

布の計算はAsync Computeで裏処理します。骨の確定から布の描画までの間に並行して処理するため、負荷は隠れやすくなります（既定の設定の場合）。

参考値: 10,000頂点の服の場合（既定のリダクションにより、計算するのは6,952頂点）

| | 軽量モード（既定） | 通常モード |
| --- | ---: | ---: |
| GPU時間 | 約0.4 ms | 約1.1 ms |
| 曲げ拘束 | なし | あり |
| 自己衝突 | なし | あり |

- スペック: GeForce RTX 4070 Ti / Core i7-13700K / Windows 11 / UnrealEngine5.8.4 / D3D12
- 条件: キャラクター1体の歩行、60Hz、既定の設定


## 詳しい情報

- [設定項目](Manual/Settings.md)
- [ソフトボディの設定](Manual/Settings.md#腕胸厚みのある衣装を動かす)
- [仕組み](Manual/HowItWorks.md)

## 開発について

このプラグインは、AIコーディングエージェントを使って開発しています。

## ライセンス

[MIT](LICENSE)
