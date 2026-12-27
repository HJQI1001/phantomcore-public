// PhantomCore Phase 3 M3-0b: standalone gVisor systrap runner (Apache-2.0 upstream platform).
package main

import (
	"encoding/binary"
	"flag"
	"fmt"
	"net"
	"os"
	"runtime"
	"strings"
	"time"

	"golang.org/x/sys/unix"
	"gvisor.dev/gvisor/pkg/context"
	"gvisor.dev/gvisor/pkg/cpuid"
	"gvisor.dev/gvisor/pkg/hostarch"
	"gvisor.dev/gvisor/pkg/memutil"
	"gvisor.dev/gvisor/pkg/sentry/arch"
	"gvisor.dev/gvisor/pkg/sentry/memmap"
	"gvisor.dev/gvisor/pkg/sentry/pgalloc"
	"gvisor.dev/gvisor/pkg/sentry/platform"
	"gvisor.dev/gvisor/pkg/sentry/platform/systrap"
	"gvisor.dev/gvisor/pkg/sentry/usage"
	"gvisor.dev/gvisor/pkg/timing"
	"gvisor.dev/gvisor/pkg/usermem"
)

type minMM struct {
	usermem.IO
	as platform.AddressSpace
}

func (m *minMM) MMap(_ context.Context, _ memmap.MMapOpts) (hostarch.Addr, error) {
	return 0, unix.ENOSYS
}
func (m *minMM) AddressSpace() platform.AddressSpace { return m.as }
func (m *minMM) FindVMAByName(_ hostarch.AddrRange, _ string) (hostarch.Addr, uint64, error) {
	return 0, 0, unix.ENOENT
}

func readTrim(path string) string {
	b, err := os.ReadFile(path)
	if err != nil {
		return fmt.Sprintf("<err:%v>", err)
	}
	return strings.Trim(string(b), " \t\r\n\x00")
}

func checkSock(sockPath string) error {
	addr := &net.UnixAddr{Name: sockPath, Net: "unixpacket"}
	conn, err := net.DialUnix("unixpacket", nil, addr)
	if err != nil {
		return fmt.Errorf("dial %s: %w", sockPath, err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(3 * time.Second))

	// PC_GPU_HELLO: magic=0x55504750, version=1, type=1, seq=1, len=0, status=0, n_fds=0
	var hdr [24]byte
	binary.LittleEndian.PutUint32(hdr[0:4], 0x55504750)
	binary.LittleEndian.PutUint16(hdr[4:6], 1)
	binary.LittleEndian.PutUint16(hdr[6:8], 1)
	binary.LittleEndian.PutUint32(hdr[8:12], 1)
	if _, err := conn.Write(hdr[:]); err != nil {
		return fmt.Errorf("write hello: %w", err)
	}
	var resp [64]byte
	n, err := conn.Read(resp[:])
	if err != nil {
		return fmt.Errorf("read reply: %w", err)
	}
	if n < 24 {
		return fmt.Errorf("short reply: %d bytes", n)
	}
	magic := binary.LittleEndian.Uint32(resp[0:4])
	rtype := binary.LittleEndian.Uint16(resp[6:8])
	status := int32(binary.LittleEndian.Uint32(resp[16:20]))
	fmt.Printf("PC_GVISOR: sock_reply n=%d magic=0x%08x type=%d status=%d\n", n, magic, rtype, status)
	if magic != 0x55504750 {
		return fmt.Errorf("unexpected magic: 0x%08x", magic)
	}
	if status != 0 {
		return fmt.Errorf("unexpected status: %d", status)
	}
	return nil
}

func main() {
	mode := flag.String("mode", "selftest", "execution mode (selftest)")
	sockPath := flag.String("sock", "", "optional Unix SEQPACKET socket path for handshake check")
	flag.Parse()

	if *mode != "selftest" {
		fmt.Printf("PC_GVISOR: unsupported_mode=%q\n", *mode)
		os.Exit(1)
	}

	fmt.Printf("PC_GVISOR: start mode=%s uid=%d euid=%d pid=%d pagesize=%d selinux=%s\n",
		*mode, os.Getuid(), os.Geteuid(), os.Getpid(), os.Getpagesize(), readTrim("/proc/self/attr/current"))

	if *sockPath != "" {
		if err := checkSock(*sockPath); err != nil {
			fmt.Printf("PC_GVISOR: sock_handshake=FAIL err=%v\n", err)
			fmt.Printf("PC_GVISOR: result=FAIL reason=sock_handshake\n")
			os.Exit(13)
		}
		fmt.Printf("PC_GVISOR: sock_handshake=PASS path=%s\n", *sockPath)
	}

	cpuid.Initialize()
	p, err := systrap.New(platform.Options{
		DisableSyscallPatching: true,
		DisableFastPath:        true,
		StartupTimer:           timing.New("pc_gvisor", time.Now()),
	})
	if err != nil {
		fmt.Printf("PC_GVISOR: systrap_init=FAIL err=%v\n", err)
		os.Exit(2)
	}
	fmt.Printf("PC_GVISOR: systrap_init=PASS min=%#x max=%#x\n", p.MinUserAddress(), p.MaxUserAddress())

	as, err := p.NewAddressSpace(platform.AddressSpaceOptions{DisableSyscallPatching: true})
	if err != nil {
		fmt.Printf("PC_GVISOR: new_address_space=FAIL err=%v\n", err)
		os.Exit(3)
	}
	defer as.Release()

	fd, err := memutil.CreateMemFD("pc-gvisor-guest", 0)
	if err != nil {
		fmt.Printf("PC_GVISOR: memfd=FAIL err=%v\n", err)
		os.Exit(4)
	}
	mf, err := pgalloc.NewMemoryFile(os.NewFile(uintptr(fd), "pc-gvisor-guest"), pgalloc.MemoryFileOpts{})
	if err != nil {
		fmt.Printf("PC_GVISOR: memory_file=FAIL err=%v\n", err)
		os.Exit(5)
	}
	defer mf.Destroy()

	pageSz := uint64(os.Getpagesize())
	fr, err := mf.Allocate(pageSz*2, pgalloc.AllocOpts{Kind: usage.Anonymous})
	if err != nil {
		fmt.Printf("PC_GVISOR: alloc=FAIL err=%v\n", err)
		os.Exit(6)
	}

	msg := []byte("PC_GVISOR_EXEC_OK\n")
	buf := make([]byte, pageSz*2)
	// ARM64: svc #0; mov x8, #94 (exit_group); mov x0, #0; svc #0
	binary.LittleEndian.PutUint32(buf[0:4], 0xd4000001)
	binary.LittleEndian.PutUint32(buf[4:8], 0xd2800bc8)
	binary.LittleEndian.PutUint32(buf[8:12], 0xd2800000)
	binary.LittleEndian.PutUint32(buf[12:16], 0xd4000001)
	copy(buf[0x100:], msg)

	if _, err := unix.Pwrite(mf.FD(), buf, int64(fr.Start)); err != nil {
		fmt.Printf("PC_GVISOR: pwrite=FAIL err=%v\n", err)
		os.Exit(7)
	}

	base := hostarch.Addr(0x200000)
	if err := as.MapFile(base, mf, fr, hostarch.ReadExecute, true); err != nil {
		fmt.Printf("PC_GVISOR: map_file=FAIL err=%v\n", err)
		os.Exit(8)
	}

	ctx := context.Background()
	pctx := p.NewContext(ctx)
	defer pctx.Release()

	ac := arch.New(arch.ARM64)
	ac.SetIP(uintptr(base))
	ac.SetStack(uintptr(base) + uintptr(pageSz*2))
	ac.Regs.Regs[8] = 64 // SYS_write
	ac.Regs.Regs[0] = 1  // stdout
	ac.Regs.Regs[1] = uint64(base) + 0x100
	ac.Regs.Regs[2] = uint64(len(msg))

	mm := &minMM{as: as}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()

	execOK := false
	gotMsg := ""
	for step := 0; step < 8; step++ {
		si, at, err := pctx.Switch(ctx, mm, ac, -1)
		if err != nil {
			fmt.Printf("PC_GVISOR: switch_err step=%d sig=%+v at=%+v err=%v ip=%#x\n", step, si, at, err, ac.IP())
			os.Exit(9)
		}
		nr := ac.SyscallNo()
		switch nr {
		case 64: // SYS_write
			off := int64(ac.Regs.Regs[1]-uint64(base)) + int64(fr.Start)
			rb := make([]byte, ac.Regs.Regs[2])
			if _, rerr := unix.Pread(mf.FD(), rb, off); rerr != nil {
				fmt.Printf("PC_GVISOR: pread_write_buf=FAIL err=%v\n", rerr)
				os.Exit(10)
			}
			gotMsg = string(rb)
			fmt.Printf("PC_GVISOR: trapped_write=%q\n", gotMsg)
			ac.SetReturn(uintptr(len(rb)))
		case 94: // SYS_exit_group
			fmt.Printf("PC_GVISOR: trapped_exit_group code=%d\n", ac.Regs.Regs[0])
			execOK = (gotMsg == string(msg))
			goto done
		default:
			fmt.Printf("PC_GVISOR: unexpected_syscall nr=%d ip=%#x\n", nr, ac.IP())
			os.Exit(11)
		}
	}

done:
	if !execOK {
		fmt.Printf("PC_GVISOR: result=FAIL execOK=false got=%q\n", gotMsg)
		os.Exit(12)
	}
	fmt.Printf("PC_GVISOR: result=PASS\n")
}
