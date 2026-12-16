# CH32V307 USB CDC echo bring-up

YD-CH32V307VCT6 板的 USB CDC echo 韌體：電腦插上後出現虛擬 COM port，
打字會 echo 回來。基於 WCH 官方 EVT 的 USBFS SimulateCDC 範例改造
（原範例是 CDC↔USART2 橋接，這版拿掉 UART、改成 echo），
vendor/ 內是官方 SDK 檔案（保留原始版權標頭）。

## USB port

- 用的是 **USBFS 全速控制器，PA11/PA12**。
- 板子有兩個 USB-C 口，一個 FS（PA11/12）、一個 HS（PB6/7），
  左右對應未知：**兩個口都試**，插對的那個才會出現 COM port
  （插錯口只會供電、LED 紅燈慢閃）。
- 線要用能傳資料的 Type-C 線，不要用純充電線。

## 燒錄

檔案：`build/ch32v307-usb-cdc.hex`（或 .bin，位址 0x08000000）。

- 用你已驗證的方法：MounRiver 下載，或 WCH-LinkUtility
  **不要勾 Erase All**（勾了程式不執行，2026-12-16 實測），
  需要時照你的方法開 read-protect lock 讓程式執行。
- 燒完拔掉 WCH-Link，按 RST（BOOT0 不要按）。

## 預期行為（Windows）

- 裝置管理員出現新的 COM port（USB 串行裝置），
  VID 0x1A86、PID 0xFE0C，產品名 "USB Serial"。
  Windows 10/11 內建 usbser 驅動，通常不用另外裝。
- LED：紅燈（PA15）慢閃 = 等待列舉/還沒插對口；
  藍燈（PB4）常亮、紅燈滅 = 已列舉（COM port 出現）；
  打字時藍燈會跟著封包切換閃爍。

## 測試 echo

1. 開串口終端（PuTTY / Tera Term / Arduino Serial Monitor 都可），
   選新出現的 COM port，baud 任意（115200 8N1 即可，CDC 不看實際 baud）。
2. 開啟連線時應收到一行 banner：
   `CH32V307 USB CDC echo ready - type to echo.`
   （banner 在 DTR 觸發時送；有些終端要先開 DTR 才看得到，
   看不到也不代表壞，直接打字測試。）
3. 打任意字元，應立刻 echo 回來。

## 建置

`make`（本機用 clang/lld；有 riscv-none-elf-gcc 或
riscv64-unknown-elf-gcc 時自動改用 GCC）。
時鐘：SystemInit 設定 HSE 8MHz → PLL 96MHz SYSCLK，
USBFS 48MHz 由 USB PHY PLL 產生（D8C 路徑）。

## 未驗證事項

- 尚未在實體板驗證（只完成本機編譯 + 向量表/ISR 反組譯檢查）。
- startup 刻意不寫 corecfgr/INTSYSCR/mstatus-FS（bring-up 時含這些
  寫入的版本沒跑起來，雖然後來發現主因可能是 Erase All）；
  中斷用 clang machine-interrupt prologue，不依賴硬體堆疊。
- 板上 8MHz HSE 晶振假設存在且正常；若 HSE 不起振，
  SystemInit 會卡在等 HSE ready，LED 完全不亮。
