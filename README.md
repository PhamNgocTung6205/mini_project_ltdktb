# sbpipe — Bài tập lớn Lập trình điều khiển thiết bị

`sbpipe` phát triển từ driver `simplebuf` của Lab 5.3. Khi nạp, module tự tạo
`/dev/sbpipe0` và `/dev/sbpipe1` với major động. Mỗi thiết bị có một FIFO
riêng, mutex và hai hàng đợi cho tiến trình đọc và ghi.

Driver hỗ trợ I/O chặn, `O_NONBLOCK`, `poll()` và ghi nguyên tử từ 1 đến
64 byte. Dung lượng mặc định là 4096 byte mỗi thiết bị. Module yêu cầu
`capacity >= 64` để có thể chứa trọn một lần ghi nguyên tử lớn nhất.

## Mã nguồn

| Tệp | Chức năng |
|---|---|
| [sbpipe.c](btl-sbpipe/driver/sbpipe.c) | Driver và nhánh đối chứng `SBPIPE_MUTATION` |
| [Makefile](btl-sbpipe/Makefile) và [Kbuild](btl-sbpipe/driver/Makefile) | Biên dịch hai bản module và đóng gói bộ kiểm thử |
| [functional.c](btl-sbpipe/tests/functional.c) | Kiểm tra các thao tác I/O, tín hiệu, lỗi và truy cập đồng thời |
| [stress.c](btl-sbpipe/tests/stress.c) | Kiểm tra toàn vẹn dữ liệu với 4 luồng ghi và 4 luồng đọc |
| [run_tests.sh](btl-sbpipe/scripts/run_tests.sh) | Nạp, gỡ module, chạy toàn bộ 21 ca và giám sát dmesg |
| [Bảng kiểm thử](btl-sbpipe/docs/TEST_PLAN.md) | Đối chiếu yêu cầu, điều kiện ban đầu, các bước và tiêu chí đạt |

## 1. Biên dịch trên máy chủ

Môi trường thực nghiệm là Ubuntu 24.04 LTS x86-64 chạy trong QEMU với
kernel `7.0.0-sbpipe`, 4 vCPU và 2 GiB RAM. Các lệnh sau chạy trên Ubuntu
x86-64 hoặc WSL Ubuntu, từ thư mục gốc của repo.

```bash
sudo apt update
sudo apt install -y build-essential flex bison bc libelf-dev libssl-dev \
  libncurses-dev curl xz-utils cpio kmod qemu-system-x86 qemu-system-common
cd btl-sbpipe
make kernel
make
```

[Script build kernel](btl-sbpipe/scripts/build_kernel.sh) tải Linux 7.0,
kiểm tra SHA-256 và bật SMP, lockdep, DEBUG_ATOMIC_SLEEP, virtio và 9p.
Lần đầu cần biên dịch kernel. Khi chỉ sửa driver hoặc test, chạy lại `make`.

Kbuild biên dịch module với `W=1` và `-Werror`. GCC biên dịch chương trình
kiểm thử với `-Wall -Wextra -Werror -pthread`. Gói `build/sbpipe.tar.gz`
chứa `normal/sbpipe.ko`, `broken/sbpipe.ko`, hai chương trình kiểm thử,
script chạy và tệp phiên bản kernel.

## 2. Khởi động máy ảo

Chuẩn bị ảnh đĩa Ubuntu x86-64 dạng raw, hệ thống tệp ext4 trực tiếp trên
`/dev/vda`, có console `ttyS0` như Lab 1. Trong guest cần Bash, sudo, kmod,
util-linux, coreutils, gzip, tar, grep và awk. Ảnh đĩa do người chạy cung cấp.

Từ thư mục `btl-sbpipe` trên máy chủ, chạy [boot.sh](btl-sbpipe/scripts/boot.sh).
Đường dẫn mặc định của ảnh đĩa là `~/rootfs.img`.

```bash
./scripts/boot.sh
```

Nếu ảnh đĩa ở vị trí khác, dùng `ROOTFS=/duong/dan/rootfs.img ./scripts/boot.sh`.
QEMU dùng snapshot cho đĩa hệ thống. Thư mục chia sẻ `sblogs` lưu kết quả
trên máy chủ sau khi tắt máy ảo.

## 3. Nạp module và chạy kiểm thử trong guest

Đăng nhập vào Ubuntu trong QEMU rồi chạy các lệnh sau. Kiểm tra
`uname -r` trả về `7.0.0-sbpipe` và `nproc` trả về 4.

```bash
uname -r
nproc
sudo mkdir -p /mnt/sbkit /mnt/sblogs
sudo mount -t 9p -o trans=virtio,version=9p2000.L,ro sbkit /mnt/sbkit
sudo mount -t 9p -o trans=virtio,version=9p2000.L sblogs /mnt/sblogs
mkdir -p ~/sbpipe
cd ~/sbpipe
tar xzf /mnt/sbkit/sbpipe.tar.gz
sudo ./run_tests.sh
echo "Exit code = $?"
```

Script tự nạp và gỡ từng phiên bản. Khi muốn kiểm tra thủ công sau khi
script kết thúc, có thể chạy riêng các lệnh sau trong cùng thư mục guest.

```bash
sudo insmod normal/sbpipe.ko capacity=128
ls -l /dev/sbpipe0 /dev/sbpipe1
cat /sys/module/sbpipe/parameters/capacity
sudo rmmod sbpipe
```

## 4. Đọc kết quả

- **TC12** chạy trước trên bản cố ý nhả mutex sớm. Hai tiến trình cùng ghi
  hai khối 64 byte. Script yêu cầu phát hiện sai dữ liệu với mã thoát 12,
  sau đó kiểm tra lại TC12 trên bản chuẩn.
- **TC20** chạy ít nhất 60 giây. Mỗi bản ghi 64 byte có mã luồng ghi,
  số thứ tự, dữ liệu và giá trị kiểm tra. Reader kiểm tra nội dung và
  đánh dấu số thứ tự để phát hiện mất, trùng, sai hoặc thừa bản ghi.
- **TC21** yêu cầu kernel từ chối gỡ khi còn file mở và thu hồi thiết bị
  sau khi đóng hết file.

Script trả về 0 khi phát hiện đúng lỗi đối chứng, bản chuẩn đạt 21/21 ca
và quá trình theo dõi kernel hoàn tất mà không phát hiện oops, BUG hay
WARNING. Mỗi lượt chạy tạo một thư mục riêng trong `btl-sbpipe/logs/`
trên máy chủ khi đã gắn `sblogs`. Giữ nguyên `tests.log`, `dmesg-test.log`
và `dmesg-full.log` cho phụ lục báo cáo.
