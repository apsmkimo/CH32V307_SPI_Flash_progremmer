# MSC v2.1 測試說明（修 2026-12-17 11:32 log 的疑似 bug）

## 發生什麼事（假說，尚未由你的 eject 結果證實）

你 v2 的 log：

```
[MSC] streaming program started (erase-on-write)
[MSC] detected FLASH.ROM size=0 start_cluster=0 (streaming)
[MSC] streaming program started (erase-on-write)
[MSC] detected FLASH.ROM size=670 start_cluster=7 start_lba=153 (streaming)
```

推測主機順序是：先建 dir entry（size=0、cluster=0）→ 寫 data
sector → 關檔時才把 dir 更新成 size=670、cluster=7。
v2 有兩個問題疊在一起：

1. cluster 0→7 被當成「新的一次複製」，`prog_reset()` 重啟
   （所以 log 出現兩次 `streaming program started`）。
2. cluster 還未知期間到達的 data sector 不進燒錄 window，
   只進 4-sector cache，之後永遠不會被燒。

結果 finalize 會判 `FAIL: incomplete`（received 0 of 2
sectors），即使主機複製看起來成功。這是假說：你還沒回報
v2 eject 的結果；host 模擬用完全相同順序已重現這個 FAIL。

## v2.1 改了什麼（只動 `src/msc.c` 邏輯 + 版本字串）

- 同名、還在 RECEIVING 時 cluster 0→valid 不再當新複製，
  不重啟、不再印第二次 `streaming program started`。
- dir entry 已出現但 cluster 未知期間，data sector 先進
  16KB reorder window；cluster 一填入就 flush 燒錄。
- 防誤燒：未知期間混進 window 的系統/其他檔案 sector，
  在 chain 已完整覆蓋檔案大小時、以及 finalize 做
  contiguous fallback 前，會被 purge 丟棄，不會被燒進
  Flash。
- 版本字串更新 v2.1（CDC banner、README.TXT、STATUS.TXT）。

Host 模擬測試（`tests/host_test.c`）新增兩個案例並全過
（ALL PASS）：670B 上述順序 eject PASS 且 Flash 內容一致；
9000B 非連續 cluster（7→9）混入 cluster 8 系統 sector
不誤燒 PASS。原有 3000B、11845B 亂序、不完整 FAIL、
geometry 測試都保留通過。韌體編譯零 warning，
`build/ch32v307-msc-v21.hex`（.bin 27456 bytes）。
**尚未上實體板驗證。**

## 你要怎麼測

**警告：拖檔會真的擦寫 SPI Flash 從位址 0 開始的 sector。**

- **若 v2 eject 已經 PASS**：不用急著重測，v2.1 留到下次
  拖檔前再燒即可，它只是對這種主機寫入順序更安全。
- **若 v2 eject 是 FAIL incomplete**（或還沒 eject）：
  1. 燒 `build/ch32v307-msc-v21.hex`，插 FS 口（藍燈亮、
     有 COM port 那邊），先開 COM port（115200）。
     Banner 應顯示 `CDC+MSC v2.1 ready`。
  2. 把同一個 670B `Flash.rom` 再拖進 FLASH PROG 磁碟。
     預期 log 只出現**一次** `streaming program started`，
     然後 `detected FLASH.ROM size=670 start_cluster=7 ...`。
  3. 系統「退出」磁碟（或 COM 按 `f`）。預期：

     ```
     [MSC] verifying 670 bytes, CRC32 readback...
     [MSC] CRC expected=XXXXXXXX readback=XXXXXXXX
     [MSC] PASS: programmed + CRC32 verify OK
     ```

     兩個 CRC 相同、藍燈常亮。
  4. 若還是 FAIL，把完整 `[MSC]` log 貼回來。

v2 原始目錄未動；本目錄是獨立副本，未 push GitHub。
