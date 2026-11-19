# ESP32固件

对应ESP32-S3-DevKitC-1、DHT22、MQ-135和MQTT链路。

## GPIO约定

- DHT22 DATA：GPIO4
- MQ-135 AO：GPIO1（ADC1）
- DHT22建议使用4.7k上拉
- MQ-135使用5V供电；AO通过两个10kΩ电阻分压后接GPIO1

## 配置与烧录

修改`src/main.cpp`中的WiFi、MQTT服务器、设备ID和房间标识，然后使用PlatformIO编译烧录。

固件启动后通过NTP校时，发布：

`home/{room}/{device}/data`

状态遗嘱：

`home/{room}/{device}/status`

MQTT消息包含`device_id`、`room`、`ts`、`temp`、`humi`、`aq_raw`、`aq_index`、`rssi`和`flag`字段。

MQ-135的`aq_index = R0 / Rs`是相对空气指数，不是CO₂ ppm。烧机并标定后，通过固件中的Preferences键`mq135_r0`更新基线。
