# Chiffon（シフォン）- GPU Cloth for UnrealEngine

UnrealEngineでGPUクロスシミュレーションするプラグインです。スキンメッシュの服や髪を揺らす用途に使います。

## 導入方法

AIエージェント（Claude、ChatGPTなど）に丸投げしてください。

```
https://github.com/ruyo/Chiffon と https://github.com/ruyo/VRM4U 導入して、モデルをインポート、Chiffonで揺れを設定して
```

## 導入方法 段階的

1. UnrealEngine5.8以降をインストールする
2. AIエージェントにこのように依頼して、対象プロジェクトに導入してもらう

```
https://github.com/ruyo/Chiffon 導入して
```

VRM4Uは必須ではありませんが、導入すればVRMモデルを利用してお手軽に検証環境を作れます。使う場合は、以下のように依頼して導入してもらいます。

```
https://github.com/ruyo/VRM4U 導入して
```

## 利用方法 段階的

1. Epic公式の[UnrealEngineのSkill](https://github.com/EpicGames/unreal-engine-skills-for-claude-code-plugin)を入れる。
    アドレスを渡して設定を依頼してください。どのエージェントでもいい感じにしてくれます。
2. プロジェクトのプラグイン設定で、MCPプラグイン（Unreal MCP と All Toolsets）を有効にする
3. VRMファイルを用意し、AIエージェントにフルパスを伝えてインポートを依頼する
4. AIエージェントにChiffonでの揺れの設定を依頼する
5. 完了

```
D:\VRM\MyAvatar.vrm をインポートして、Chiffonでスカートと髪の揺れを設定して。
```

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
- [仕組み](Manual/HowItWorks.md)

## ライセンス

[MIT](LICENSE)
