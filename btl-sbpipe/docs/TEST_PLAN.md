# Đối chiếu yêu cầu với ca kiểm thử

Số H01–H11 theo thứ tự các dòng trong bảng hành vi của đề. C1–C4 là bốn mục cấu trúc. Đ1 kiểm tra đúng một lần, Đ2 kiểm tra ngủ và khóa, Đ3 kiểm tra log kernel. Mỗi ca chức năng bắt đầu với module mới, hai FIFO rỗng dung lượng 128 byte, trừ trường hợp ghi rõ. Thiết bị mặc định là sbpipe0. Mọi sai khác, lỗi ngoài dự kiến hay timeout đều trượt. Giới hạn 15 giây cho từng lần chạy functional, 120 giây cho stress.

| Mã | Yêu cầu | Ban đầu và thao tác | Điều kiện đạt |
|---|---|---|---|
| TC01 | C1, C2 | Chưa nạp. Nạp mặc định, so sánh /dev, sysfs và /proc/devices. | Hai node ký tự có chung major động và minor 0, 1. |
| TC02 | C3 | Nạp mặc định rồi 63 và 128. Với mỗi cỡ hợp lệ, ghi quá một byte, ghi tiếp và đọc hết. | Nhận 4096 hoặc 128, tiếp theo EAGAIN, đọc đúng. Từ chối 63. |
| TC03 | H01, H04 | Mở RDWR. Đọc và ghi 0 byte, ghi rồi đọc 7 byte gồm NUL. | Hai lần đầu trả 0. Đúng cả 7 byte. |
| TC04 | H01 | Ghi ABC rồi DEF. Đọc 2 rồi yêu cầu 10 byte. | Nhận AB rồi CDEF, không đọc lặp. |
| TC05 | H01, H04 | Ghi 100, đọc 80, ghi 70, đọc 90 byte theo mẫu. | Đúng thứ tự byte 80 đến 169 qua điểm vòng. |
| TC06 | C3, Đ2 | Mở RDWR ở 0, đọc 1 khi chưa có writer. Cho reader 0 chờ, ghi đầy 1 rồi ghi 0. | 1 ban đầu EOF. Reader 0 chỉ nhận byte của 0, dữ liệu 1 còn nguyên. |
| TC07 | C4 | Mở RDWR và gọi lseek về 0 với SEEK_SET. | Trả -1, errno là ESPIPE. |
| TC08 | H02, Đ2 | RDWR, reader ngủ chờ 5 byte. Ghi HELLO trên cùng fd. | Thấy trạng thái ngủ S rồi nhận đúng HELLO. |
| TC09 | H03, Đ2 | Mở reader, WRONLY và RDWR. Đóng từng writer. Mở lại, ghi end rồi đóng. | Chờ đến lần đóng cuối, nhận 0. Lần sau đọc end rồi EOF cả khi NONBLOCK. |
| TC10 | H05, Đ2 | Ghi đầy 128, chặn writer 1 byte. Đọc 1 byte. | Writer ngủ rồi trả 1. Còn 127 byte cũ rồi W. |
| TC11 | H04 | Ghi 125 rồi yêu cầu ghi thêm 65 byte. | Trả 3, đọc đúng 128 byte đã ghi. |
| TC12 | H06, Đ1 | Cho hai tiến trình cùng ghi hai khối A và B, mỗi khối 64 byte. Đọc 128. | Chỉ chấp nhận AB hoặc BA nguyên khối. Bản bỏ khóa phải sai dữ liệu. |
| TC13 | H06, Đ2 | Đã ghi 100. Cho writer ghi 64, đọc 20 rồi 16 byte. Kiểm tra poll khi chờ. | Ngủ khi trống 28 và 48. Khi trống 64, ghi đủ 64, FIFO đúng. |
| TC14 | H07 | Mở RDWR NONBLOCK, đọc 1 byte khi rỗng. | Trả -1 với EAGAIN. |
| TC15 | H07, H06 | NONBLOCK, còn 28, thử ghi 64. Lấp 28, thử ghi 1 và 65. | Ba lần đều EAGAIN, 128 byte gốc đúng. |
| TC16 | H08 | Gửi SIGUSR1 cho reader ngủ trên RDWR rỗng, không SA_RESTART. | Trả -1 EINTR. Ghi và đọc lại S được. |
| TC17 | H08 | Ghi đầy, gửi SIGUSR1 cho writer đang ngủ. | Trả -1 EINTR. Còn nguyên 128 byte. |
| TC18 | H09 | Đặt head ở 120, ghi 32. Đọc và ghi với 0 hoặc 8 byte hợp lệ trên 32, phần sau PROT_NONE. | Bốn lần EFAULT. Ghi thêm 96 và đọc đúng toàn bộ 128 byte. |
| TC19 | H10 | Poll khi rỗng, có 1, đầy, còn 127 rồi rỗng. Chặn poll cả hai chiều. | OUT, cả hai, IN, cả hai, OUT. Cả hai lượt chờ đều thức đúng cờ. |
| TC20 | H01–06, Đ1–2 | Mặc định 4096. 4 writer và 4 reader chạy từ 60 giây, kiểm từng bản ghi 64 byte đến EOF. | Cả 8 có hoạt động. Tổng bằng nhau. Không mất, trùng, sai hay thừa. |
| TC21 | H11 | Giữ fd thiết bị 1 và thử gỡ. Đóng fd, gỡ lại. | Bị từ chối khi mở. Sau đó sạch module, class, node và major. |

Đ3 áp dụng cho TC01–TC21 và cả lượt đối chứng. Đọc dmesg liên tục từ trước insmod đến sau rmmod, kiểm tra mốc BEGIN và END, lỗi kernel, mất bộ giám sát. Đ2 còn được kiểm tra bằng lockdep, DEBUG_ATOMIC_SLEEP và rà soát vị trí nhả mutex trước khi đợi. Một lần chạy thành công chỉ là bằng chứng cho khối lượng và lịch thực thi đã quan sát.
