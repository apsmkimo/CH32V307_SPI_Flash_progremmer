# CH32V307 SPI 擦寫校驗測試 v3（第一階段）

在 JEDEC v2（CDC 已實測通、JEDEC ID 讀到 Macronix C2 20 1A =
MX25L51245G / MX66L51235F 家族，512Mbit/64MB，3.3V）之上，
加擦除 + 寫入 + 校驗測試。官方 startup 底座不變。
本地編譯零 warning（.bin 8492 bytes），尚未上實體板驗證。

## 接線（同 v2，斷電接，只接 3.3V Flash）

| Flash 腳位 | 訊號 | 接到 |
|---|---|---|
| 1 | CS# | PA4（絲印 A4） |
| 2 | DO / MISO | PA6（絲印 A6） |
| 3 | WP# | 3.3V |
| 4 | GND | GND |
| 5 | DI / MOSI | PA7（絲印 A7） |
| 6 | CLK | PA5（絲印 A5） |
| 7 | HOLD# | 3.3V |
| 8 | VCC | 板子 3.3V |

## 指令（COM port，插全速口＝藍燈亮那邊）

- `i`：JEDEC ID + status
- `r`：讀前 16 bytes @0x00000000（READ4B 0x13）
- `t`：顯示警告並 arm 測試（不執行）
- `T`：執行測試（必須先按 t；按其他鍵取消 arm）
- `?`：說明；其他字 echo

## 測試內容（t → T）

目標 sector：**0x3FFF000**，64MB 晶片最後一個 4KB sector，
避開常見 boot 區。注意：該 sector 原內容會被擦掉。

1. WREN (0x06) + SE4B (0x21) 擦除 4KB，poll WIP（timeout 2s）
2. 驗證整個 4KB 全為 FF
3. PP4B (0x12) 寫入 page0 256B 位址衍生圖案，poll（timeout 1s）
4. READ4B 讀回比對
5. PP4B 寫入 page1（+0x100）反相圖案，poll
6. 讀回比對

每步印進度；失敗印 FAIL + 原因（mismatch 含 offset、got/want）。
全部通過印 `PASS: erase + program x2 + verify OK`。

預期輸出：

```
TEST start: sector 0x3FFF000 (last 4KB of 64MB)
1) WREN + SE4B erase...
2) erase done, verify all FF (4KB)...
3) erased OK, program page0 pattern...
4) verify page0...
5) page0 OK, program page1 inverted @+0x100...
6) verify page1...
PASS: erase + program x2 + verify OK
```

## 4-byte 定址說明

64MB > 16MB，需要 4-byte 位址。用 Macronix/JEDEC 標準的
4-byte opcode（READ4B 0x13、PP4B 0x12、SE4B 0x21），
不需要先下 EN4B 切換模式，也不會改變晶片的定址模式狀態，
測試完晶片仍在預設 3-byte 模式，對其他工具無影響。

## LED

藍燈常亮＝已列舉，打字切換；紅燈每下 SPI 操作切換；
未列舉紅慢閃。
