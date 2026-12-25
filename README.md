# ESP32 WiFi Radio DAC

ESP32内蔵DAC（GPIO25=L / GPIO26=R）で鳴らすWiFiネットラジオです。
240x320 TFTにクリスマスツリーと雪を表示しながら、SomaFMのMP3ストリームを再生します。

![front](images/front-800.jpg)
![back](images/back-800.jpg)

動画: https://www.instagram.com/reels/DhRgym1TjWR/

## 特徴
- 外付けI2S DACなし。ESP32内蔵8bit DACを直接駆動
- タッチでCH1-CH4選局、選局名表示
- 前回CHとタッチ補正値をNVSに保存。補正やり直しはシリアルで大文字 C
- 音量はアナログVR（PAM8403基板側）

## 使い方
1. srcのスケッチのSSID / PASSWORDに自分の値を入れる
2. `src/XMAS1.png`（ツリー画像）をSDカードのルートにコピーする
3. 書き込んで起動。初回はタッチ校正画面が出るので、四隅の矢印マーカーを順にタッチする
4. 2回目からは校正なしで前回CHから起動する。校正をやり直すときはシリアルで大文字 `C` を送る

![touch calibration](images/touch-calibration.jpg)

配線と切り分けの記録は [docs/ESP32-WiFiRadio-DAC.pdf](docs/ESP32-WiFiRadio-DAC.pdf)、回路図・部品表・ネットリストは `hardware/` を見てください。
