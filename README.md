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
2. SDカードにXMAS1.pngを入れる
3. 書き込んで起動

配線はdocs/wiring.md、切り分け記録はdocs/notes.md、回路図はhardware/を見てください。
