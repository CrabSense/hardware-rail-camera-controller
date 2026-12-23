# Mạch khung ray camera CrabSense

<!-- 2026-11-29 21:06 (+07): bản 2.0 - di chuyển theo mm, đặt gốc bằng lệnh, camera OV5647, đèn hồng ngoại. -->

Phần mềm ESP-IDF cho mạch JC-ESP32P4-M3-DEV: ba driver TMC2209 và camera OV5647 cắm cổng MIPI CSI.
Mạch chỉ chạy động cơ và chụp ảnh. Lịch, quyền và dữ liệu nằm ở máy chủ; kiosk điều phối.

## Chân

| ESP32-P4 | Nối với |
|---|---|
| GPIO1 / GPIO2 | Động cơ 1 (ngang) STEP / DIR |
| GPIO3 / GPIO4 | Động cơ 2 (đứng trái) STEP / DIR |
| GPIO5 / GPIO20 | Động cơ 3 (đứng phải) STEP / DIR |
| GPIO32 | EN chung, mức thấp là bật |
| GPIO33 / GPIO45 | Công tắc NC biên trái / phải |
| GPIO46 / GPIO47 | Công tắc NC biên dưới / trên |
| 3V3, GND | VIO, GND của driver |
| Cổng CSI | Camera OV5647 (điều khiển qua SCL GPIO8, SDA GPIO7) |
| Tùy chọn | Đèn hồng ngoại qua mạch đóng cắt, chọn chân bằng lệnh `lamppin` |

Nguồn động cơ (VM) cấp riêng, không lấy từ chân 3V3. Không nối đèn trực tiếp vào chân mạch.
MS1, MS2 để thấp là 8 vi bước.

Mỗi công tắc hành trình: COM nối GND chung, NC nối chân GPIO tương ứng. Chân GPIO dùng kéo lên 3,3 V;
không đưa 5 V vào GPIO. Mạch hở do chạm công tắc hoặc đứt dây đều được xem là chạm biên.
Kiểm tra sơ đồ đúng phiên bản board trước khi đấu GPIO45 vì một số board dùng chân này cho chức năng khác.
Không dùng bốn chân trên cho đèn hoặc UART/DIAG của TMC2209.

Nếu mạch camera dùng chân khác: `idf.py menuconfig` → `CrabSense rail camera`.

## Biên dịch và nạp

ESP-IDF 6.3, chip ESP32-P4 bản 3.01 trở lên, flash 16 MB, có PSRAM. Lần đầu cần Internet để tải thư viện.

Xóa cấu hình cũ trước khi biên dịch bản này (bản cũ chỉ nhận 2 MB flash, không có PSRAM).

PowerShell trong thư mục dự án:

```powershell
Remove-Item -Recurse -Force sdkconfig, sdkconfig.old, build, dependencies.lock -ErrorAction SilentlyContinue
idf.py set-target esp32p4
idf.py build
idf.py -p COMx flash monitor
```

Gõ lệnh qua cổng USB nối UART (cổng cho `monitor`), 115200. Thoát `monitor`: `Ctrl + ]`.

## Lệnh gõ trực tiếp

| Lệnh | Việc làm |
|---|---|
| `help`, `status` | Danh sách lệnh, trạng thái và cấu hình |
| `wifi TEN|MATKHAU` | Thêm Wi-Fi vào danh sách đã lưu (tối đa 5), sau đó bấm reset |
| `kiosk http://IP:8090` | Địa chỉ kiosk |
| `1 fwd`, `1 rev`, `1 stop`, `1 hz 800` | Chạy thử từng động cơ 1..3 (làm mất gốc) |
| `dir 2 1` | Đảo chiều động cơ 2 (`0` là bỏ đảo) |
| `jog x 50`, `jog z -20` | Đi thêm một đoạn mm |
| `setzero` | Đặt gốc tại vị trí hiện tại |
| `move 100 50`, `home`, `stop` | Đi tới vị trí, về gốc, dừng |
| `cal x 100 96.5` | Đã lệnh 100 mm, đo được 96.5 mm: tự sửa số xung mỗi mm |
| `spm x 40` | Đặt thẳng số xung mỗi mm |
| `speed 30`, `accel 100` | Tốc độ mm/s, tăng tốc mm/s² |
| `max 800 600` | Hành trình tối đa X, Z (mm) |
| `jogmax 100` | Đoạn tối đa mỗi lệnh khi chưa đặt gốc |
| `zone 600 400`, `zone off` | Khóa hoặc mở vùng an toàn (từ gốc đến X, Z) |
| `hold 1` | Giữ lực động cơ khi đứng yên và đã đặt gốc |
| `limits on`, `limits off` | Bật hoặc tắt bảo vệ bốn công tắc NC |
| `lamppin N`, `lamp 1` | Chân đèn, bật tắt đèn |
| `capture` | Chụp thử |

Cấu hình được lưu trên mạch. Gốc không được lưu. Bảo vệ công tắc mặc định **tắt** để bản
firmware mới không khóa ray chưa lắp đủ bốn công tắc. Sau khi đấu đủ dây, kiểm tra `status`
thấy cả bốn ở mức 0 rồi mới gõ `limits on`. Khi công tắc tác động trong lúc chạy, ESP ngừng
phát xung trước nhịp tiếp theo, giữ lực động cơ, bỏ gốc và lưu sự cố trong lịch sử. Kiểm tra nguyên nhân;
nếu cần dịch tay sau khi đã kiểm tra cơ khí, tắt bảo vệ NC trên Web trước khi điều khiển. Khi NC bật,
không cho chạy nếu công tắc đang tác động hoặc dây đang hở.

## Chiều và hiệu chỉnh (làm lần đầu)

1. Để cụm camera giữa hành trình. `jog x 10`: cụm phải đi ra xa góc gốc. Ngược chiều thì `dir 1 1`.
2. `1 hz 400`, `2 fwd` rồi `2 stop`, làm tương tự với `3`: hai bên đứng phải cùng đi ra xa góc gốc.
   Bên nào ngược thì `dir 2 1` hoặc `dir 3 1`.
3. Giá trị ban đầu: X 80 xung/mm (dây đai GT2, puli 20 răng, 16 vi bước), Z 400 xung/mm (vít T8 bước 8 mm).
   Lệnh `jog x 100`, đo bằng thước, rồi `cal x 100 <số đo được>`. Làm tương tự với `z`.
4. Đo hành trình thật rồi `max X Z`.

## Gốc tọa độ

<!-- 2026-11-30 17:04 (+07): mất Wi-Fi, mất mạng hoặc lỗi chuyển động thì bắt đặt lại gốc. -->

Đưa cụm camera về vạch gốc (bằng `jog`, hoặc đẩy tay khi động cơ
đang thả) rồi gõ `setzero` hoặc bấm **Đặt gốc tại đây** trên web.

Mạch tự bỏ gốc khi mất nguồn, bấm reset, mất Wi-Fi **lúc đang chạy**, chạy thử từng động cơ hoặc đổi chiều.
Kiosk gửi `unzero` sau khi mất liên lạc với máy chủ hay mạch đủ lâu, hoặc sau lỗi chuyển động.
Bỏ gốc thì động cơ được thả, khung không chạy theo tọa độ cho tới khi đặt gốc lại.

Mạch **không biết** khi cụm bị đẩy lệch hoặc động cơ mất bước lúc điện và mạng vẫn bình thường.
Gặp trường hợp đó phải bấm reset rồi đặt gốc lại.

Bốn công tắc NC dừng xung ngay tại ESP và báo biên lên Web. Khi đã nối và xác minh đúng chiều,
gõ `limits on` qua cáp USB. Nút **Tự tìm gốc và đo khung** trên Web lần lượt dò dưới,
trái, trên và phải; mạch rút khỏi từng công tắc và lưu kích thước đo được. Nếu không chạm
công tắc trong hành trình cấu hình (mặc định 500 mm mỗi trục), mạch dừng và báo `home_timeout`.
Trước khi dùng với ray dài hơn, phải xác minh hành trình thật và cấu hình giới hạn tìm phù hợp;
không tự tăng quãng dò theo suy đoán. Sau khi mất nguồn hoặc mất Wi-Fi lúc di chuyển, gốc bị xóa.
Chỉ chạy lại lệnh tìm gốc sau khi đã kiểm tra trục và cả bốn công tắc; mạch không tự chạy khi vừa có điện.

## Vùng an toàn

<!-- 2026-11-30 17:10 (+07): khóa vùng an toàn trên mạch. -->

`zone X Z` khóa vùng được chạy: từ gốc đến X, Z (mm). Mạch lưu lại, chỉ đặt được qua cáp USB.
Máy chủ hoặc web gửi giới hạn lớn hơn cũng không vượt được, và chạy thử từng động cơ bị từ chối
(cần chạy thử thì `zone off` trước).

Vùng chỉ chặn được khi **đã đặt gốc**. Chưa có gốc thì mạch không biết đang ở đâu, chỉ giới hạn
mỗi lệnh `jog` tối đa `jogmax`.

## Giao tiếp với kiosk

Chưa lưu Wi-Fi thì mạch chỉ nhận lệnh qua cáp (xem `wifi TEN|MATKHAU`);
`POST /api/provision` nhận `{"ssid","password","kioskUrl"}`.

| Đường dẫn | Nội dung |
|---|---|
| `GET /api/info` | Mã thiết bị, địa chỉ, phiên bản |
| `GET /api/status` | `m1..m3` và `rail`: `state, homed, x, z, lastId, result, error, camera, lamp, limitsEnabled, limitOpen, calibrationPhase, maxX, maxZ` |
| `POST /api/command` | `move, home, jog, setzero, unzero, stop, lamp`; chạy thử: `fwd, rev, stop, hz` kèm `channel` |
| `GET /api/capture` | Một ảnh JPEG 1280×960; lỗi camera trả 503 |

Ví dụ: `{"command":"move","id":"a1","x":100,"z":50,"speed":30,"maxX":800,"maxZ":600}`.
Trả lời `{"success":true}` hoặc `{"success":false,"error":"no_origin|limit|busy|bad_request"}`.
Lệnh trùng `id` với lệnh vừa nhận không làm khung chạy thêm. Mất Wi-Fi lúc khung đang chạy thì
khung dừng và bỏ gốc; mất Wi-Fi lúc đứng yên không tự xóa gốc.

Cứ 5 giây mạch gửi `/api/telemetry`, mỗi 15 giây gửi `/api/controllers/register` tới kiosk.

## Lưu nhiều Wi-Fi (2026-12-02 15:55)

- Ghi sẵn Wi-Fi trong code: chép `main/rail_wifi_defaults.example.h` thành `main/rail_wifi_defaults.h` (file này bị git bỏ qua), điền tối đa 5 dòng `{ "TênWifi", "matkhau", "http://IP-Kiosk:8090" }`, build và nạp. Mỗi lần bật nguồn mạch thêm các mạng này vào danh sách; nạp lại code là cập nhật mật khẩu và Kiosk.
- Vẫn thêm được mạng bằng lệnh qua cáp `wifi TEN|MATKHAU`; `kiosk URL` đặt địa chỉ Kiosk. Tổng tối đa 5 mạng, đầy thì bỏ mạng cũ nhất.
- Bật nguồn, mạch quét và nối vào mạng có sóng mạnh nhất trong danh sách; không được thì thử mạng khác. Chưa vào được thì cứ 30 giây quét và thử lại. Mất Wi-Fi lâu (25 lần liên tiếp) thì tự khởi động lại.
- Không có trang cấu hình qua Wi-Fi. Chưa hỗ trợ Wi-Fi có trang đăng nhập.
- Phần danh sách Wi-Fi được thử trên máy tính; phần nối mạng chưa thử trên mạch thật.

## Bài thử trên máy tính

```text
gcc -Wall -Imain test/test_rail_motion.c main/rail_motion.c -lm -o rail_test && ./rail_test
gcc -Wall -Imain test/test_rail_tmc.c main/rail_tmc_frame.c -o tmc_test && ./tmc_test
gcc -Wall -DJSON_FIELD_TEST main/json_field.c -o json_test && ./json_test
gcc -Wall -Imain test/test_rail_wifi.c main/rail_wifi_core.c -o wifi_test && ./wifi_test
```

## Chỉnh tay và phát hiện kẹt (2026-11-30 22:50)

- Ngoài chế độ chỉnh tay, động cơ luôn được cấp điện giữ lực, kể cả khi chưa đặt gốc (`hold 0` để tắt). Mất nguồn thì không còn lực giữ.
- `manual on` nhả lực để đẩy bằng tay, bỏ gốc, không nhận lệnh chạy. `manual off` hoặc `setzero` giữ lực lại. **Đỡ trục đứng trước khi bật.**
- Lệnh mạng: `{"command":"manual","on":1}`; tốc độ theo phần trăm: `"percent":1..100` (100 % = 8000 xung/giây mỗi trục).

### Phát hiện kẹt bằng TMC2209 (mặc định tắt)

| TMC2209 | Nối |
|---|---|
| PDN_UART cả ba | Chân RX của mạch, và chân TX qua điện trở 1 kΩ |
| Địa chỉ driver 1 (ngang) | MS1 = GND, MS2 = GND |
| Địa chỉ driver 2 | MS1 = VIO, MS2 = GND |
| Địa chỉ driver 3 | MS1 = GND, MS2 = VIO |
| DIAG mỗi driver | Một chân vào riêng của mạch |

1. `stallpins TX RX DIAG1 DIAG2 DIAG3` (chọn chân còn trống trên hàng chân của mạch), rồi `stall check`.
2. Với khung chạy thông thoáng: `sgtest x 40 20`, `sgtest z 20 40`; đặt `stallthr 1 N`, `stallthr 2 N`, `stallthr 3 N` theo gợi ý.
3. `stall on`. Thử giữ nhẹ cụm camera khi đang chạy: khung phải dừng và báo `error stall`.

Ngưỡng cao thì nhạy hơn. Chỉ phát hiện khi chạy từ 600 xung/giây (khoảng 8 % tốc độ) và sau 320 bước đầu.
Đã nối UART thì bắt buộc giữ `stallpins`; muốn bỏ thì `stallpins off` và trả MS1, MS2 về GND.
