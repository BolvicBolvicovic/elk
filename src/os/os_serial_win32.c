/**
 * @file
 * @brief Windows COM ports: DCB/COMMTIMEOUTS setup and nonblocking reads and writes over
 *        overlapped I/O; no PTYs and no `*_fd` modes.
 *
 * An open port is a slot of g_ports and its os_serial_t is OS_WIN32_SERIAL_BASE + slot.
 * COMMTIMEOUTS make a read return at once with the bytes already received; while none are, the
 * port keeps one overlapped WaitCommEvent(EV_RXCHAR) pending and its event is the "readable"
 * signal for os_wait(). A write copies the bytes into the port's own buffer and starts one
 * overlapped WriteFile; the port is writable again when it completes. The baud table is the POSIX
 * one so a config validates the same on every platform.
 */
#include <winsock2.h>
#include <windows.h>
/* <winbase.h> names its DCB parity constants PARITY_*, which are the parity_t names. */
#undef PARITY_NONE
#undef PARITY_ODD
#undef PARITY_EVEN
#undef PARITY_MARK
#undef PARITY_SPACE
#include "os/os_serial.h"
#include "os/os_error.h"
#include "os/os_wait.h"
#include "os/os_win32.h"
#include <stdio.h>
#include <string.h>

typedef struct com_port_t com_port_t;

/** @brief Sizes and timeouts of the COM port slots. */
enum
{
	COM_PORT_MAX = 32,
	COM_RX_SIZE  = 1024,
	COM_TX_SIZE  = 1024,	/**< above the longest frame, so a frame goes out in one write */
	COM_DRAIN_MS = 500,	/**< how long close waits for the last write */
	COM_POLL_MS  = 1,	/**< read poll period of a port without comm events */
};

_Static_assert(OS_WIN32_SERIAL_BASE + COM_PORT_MAX <= OS_WIN32_SERIAL_END,
	       "COM port slots exceed the os_serial_t range");

/** @brief One open COM port with its pending comm event and write. */
struct com_port_t
{
	volatile long	used;		/**< claimed by os_serial_open() */
	HANDLE		handle;
	OVERLAPPED	rx_ov;		/**< for the immediate reads */
	OVERLAPPED	ev_ov;		/**< hEvent: manual reset, set when EV_RXCHAR fires */
	OVERLAPPED	tx_ov;
	DWORD		ev_mask;	/**< written by the pending WaitCommEvent */
	bool		ev_pending;
	bool		ev_broken;	/**< comm events fail (Wine on a PTY): poll every COM_POLL_MS */
	bool		tx_pending;
	DWORD		error;		/**< first I/O failure; every later call reports it */
	u32		rx_pos;
	u32		rx_len;
	u8		rx[COM_RX_SIZE];
	u8		tx[COM_TX_SIZE];
};

static com_port_t g_ports[COM_PORT_MAX];

static const u32 g_baud_table[] = {
	50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800, 9600, 19200, 38400, 57600,
	115200, 230400, 460800, 500000, 576000, 921600, 1000000, 1152000, 1500000, 2000000,
	2500000, 3000000, 3500000, 4000000,
};

static const BYTE g_dcb_parity[] = {
	[PARITY_NONE]  = NOPARITY,
	[PARITY_EVEN]  = EVENPARITY,
	[PARITY_ODD]   = ODDPARITY,
	[PARITY_MARK]  = MARKPARITY,
	[PARITY_SPACE] = SPACEPARITY,
};

bool
os_serial_supported(void)
{
	return true;
}

bool
os_serial_fd_supported(void)
{
	return false;
}

bool
os_baud_is_standard(u32 baud)
{
	for (u32 i = 0; i < (u32)(sizeof(g_baud_table) / sizeof(g_baud_table[0])); i++)
	{
		if (g_baud_table[i] == baud)
			return true;
	}
	return false;
}

static inline com_port_t*
port_get(uintptr_t fd)
{
	com_port_t* port;

	if (fd < OS_WIN32_SERIAL_BASE ||
	    fd >= OS_WIN32_SERIAL_BASE + COM_PORT_MAX)
		return NULL;
	port = &g_ports[fd - OS_WIN32_SERIAL_BASE];
	return port->used ? port : NULL;
}

/** @brief Fills port->rx with the bytes received so far; false when there are none. */
static bool
rx_fill(com_port_t* port)
{
	COMSTAT	stat   = { 0 };
	DWORD	errors = 0;
	DWORD	n      = 0;

	/* Asks for no more than the driver holds: some drivers (and Wine) let an empty read wait
	 * for data despite the timeouts. */
	if (!ClearCommError(port->handle, &errors, &stat))
	{
		port->error = GetLastError();
		return false;
	}
	if (stat.cbInQue == 0)
		return false;
	ResetEvent(port->rx_ov.hEvent);
	if (!ReadFile(port->handle, port->rx,
		      stat.cbInQue < COM_RX_SIZE ? stat.cbInQue : COM_RX_SIZE, NULL, &port->rx_ov) &&
	    GetLastError() != ERROR_IO_PENDING)
	{
		port->error = GetLastError();
		return false;
	}
	/* The timeouts make the read complete at once; a pending one finishes without waiting. */
	if (!GetOverlappedResult(port->handle, &port->rx_ov, &n, TRUE))
	{
		port->error = GetLastError();
		return false;
	}
	port->rx_pos = 0;
	port->rx_len = n;
	return n > 0;
}

/**
 * @brief True when received bytes wait in port->rx. Otherwise leaves a WaitCommEvent pending,
 *        whose event fires when the next byte arrives.
 */
static bool
rx_ready(com_port_t* port)
{
	for (int round = 0; round < 4; round++)
	{
		DWORD n = 0;

		if (port->rx_pos < port->rx_len)
			return true;
		if (port->error)
			return false;
		if (rx_fill(port))
			return true;
		if (port->error ||
		    port->ev_broken)
			return false;
		if (!port->ev_pending)
		{
			ResetEvent(port->ev_ov.hEvent);
			if (WaitCommEvent(port->handle, &port->ev_mask, &port->ev_ov))
				continue;
			/* A failed comm event is not a line failure (reads report those): the port
			 * is polled instead. */
			if (GetLastError() != ERROR_IO_PENDING)
			{
				port->ev_broken = true;
				return false;
			}
			port->ev_pending = true;
		}
		if (!GetOverlappedResult(port->handle, &port->ev_ov, &n, FALSE))
		{
			if (GetLastError() != ERROR_IO_INCOMPLETE)
			{
				port->ev_broken  = true;
				port->ev_pending = false;
			}
			/* A byte that came in between the read and the wait may not raise the event:
			 * os_wait() reads again every slice. */
			return false;
		}
		port->ev_pending = false;
	}
	return port->rx_pos < port->rx_len;
}

/** @brief True when no write is in flight. */
static bool
tx_idle(com_port_t* port)
{
	DWORD n = 0;

	if (!port->tx_pending)
		return true;
	if (!GetOverlappedResult(port->handle, &port->tx_ov, &n, FALSE))
	{
		if (GetLastError() == ERROR_IO_INCOMPLETE)
			return false;
		port->error = GetLastError();
	}
	port->tx_pending = false;
	return true;
}

bool
os_win32_serial_entry(uintptr_t fd)
{
	return fd >= OS_WIN32_SERIAL_BASE &&
	       fd < OS_WIN32_SERIAL_END;
}

short
os_win32_serial_poll(uintptr_t fd, short events, void** handles, u32* handle_count,
		     int* wait_ms)
{
	com_port_t*	port = port_get(fd);
	short		rev  = 0;

	if (!port)
		return OS_WAIT_INVAL;
	if ((events & OS_WAIT_IN) && rx_ready(port))
		rev |= OS_WAIT_IN;
	if ((events & OS_WAIT_OUT) && tx_idle(port))
		rev |= OS_WAIT_OUT;
	if (port->error)
		rev |= OS_WAIT_ERR;
	if (rev)
		return rev;
	if ((events & OS_WAIT_IN) && port->ev_pending)
		handles[(*handle_count)++] = port->ev_ov.hEvent;
	if ((events & OS_WAIT_IN) && port->ev_broken && *wait_ms > COM_POLL_MS)
		*wait_ms = COM_POLL_MS;
	if ((events & OS_WAIT_OUT) && port->tx_pending)
		handles[(*handle_count)++] = port->tx_ov.hEvent;
	return 0;
}

u32
os_serial_baud(os_serial_t fd)
{
	com_port_t*	port = port_get((uintptr_t)fd);
	DCB		dcb  = { .DCBlength = sizeof(DCB) };

	if (!port ||
	    !GetCommState(port->handle, &dcb))
		return 0;
	return (u32)dcb.BaudRate;
}

static void
port_release(com_port_t* port)
{
	if (port->rx_ov.hEvent)
		CloseHandle(port->rx_ov.hEvent);
	if (port->ev_ov.hEvent)
		CloseHandle(port->ev_ov.hEvent);
	if (port->tx_ov.hEvent)
		CloseHandle(port->tx_ov.hEvent);
	if (port->handle != INVALID_HANDLE_VALUE)
		CloseHandle(port->handle);
	*port = (com_port_t){ .handle = INVALID_HANDLE_VALUE };
	InterlockedExchange(&port->used, 0);
}

os_serial_t
os_serial_open(bool pty, const char* label, const char* path, u32 baud,
	       u32 data_bits, parity_t parity, u32 stop_bits,
	       os_serial_t* slave_fd, char* name, size_t name_size)
{
	char		device[300];
	com_port_t*	port = NULL;
	DCB		dcb  = { .DCBlength = sizeof(DCB) };
	/* MAXDWORD, 0, 0: a read returns at once with what has been received. */
	COMMTIMEOUTS	timeouts = { .ReadIntervalTimeout = MAXDWORD };
	const char*	step;
	u32		slot;

	(void)name;
	(void)name_size;
	*slave_fd = OS_SERIAL_INVALID;
	if (pty)
	{
		fprintf(stderr, "%s PTY mode is not available on Windows\n", label);
		return OS_SERIAL_INVALID;
	}
	if ((u32)parity >= sizeof(g_dcb_parity) / sizeof(g_dcb_parity[0]))
	{
		fprintf(stderr, "cannot configure %s device '%s': invalid parity\n", label, path);
		return OS_SERIAL_INVALID;
	}
	for (slot = 0; slot < COM_PORT_MAX; slot++)
	{
		if (InterlockedCompareExchange(&g_ports[slot].used, 1, 0) == 0)
		{
			port = &g_ports[slot];
			break;
		}
	}
	if (!port)
	{
		fprintf(stderr, "cannot open %s device '%s': more than %d COM ports open\n",
			label, path, COM_PORT_MAX);
		return OS_SERIAL_INVALID;
	}
	port->handle = INVALID_HANDLE_VALUE;
	/* COM10 and above only open through the device namespace; COM1..COM9 accept it too. */
	if (strncmp(path, "\\\\", 2) == 0)
		snprintf(device, sizeof(device), "%s", path);
	else
		snprintf(device, sizeof(device), "\\\\.\\%s", path);
	port->handle = CreateFileA(device, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
				   FILE_FLAG_OVERLAPPED, NULL);
	if (port->handle == INVALID_HANDLE_VALUE)
	{
		fprintf(stderr, "cannot open %s device '%s': %s\n", label, path,
			os_error_text((int)GetLastError()));
		port_release(port);
		return OS_SERIAL_INVALID;
	}
	step = "GetCommState";
	if (!GetCommState(port->handle, &dcb))
		goto fail;
	if (baud > 0)
		dcb.BaudRate = baud;
	dcb.ByteSize          = (BYTE)data_bits;
	dcb.Parity            = g_dcb_parity[parity];
	dcb.StopBits          = stop_bits == 2 ? TWOSTOPBITS : ONESTOPBIT;
	dcb.fBinary           = TRUE;
	dcb.fParity           = parity != PARITY_NONE;
	dcb.fOutxCtsFlow      = FALSE;
	dcb.fOutxDsrFlow      = FALSE;
	dcb.fDtrControl       = DTR_CONTROL_ENABLE;
	dcb.fDsrSensitivity   = FALSE;
	dcb.fTXContinueOnXoff = TRUE;
	dcb.fOutX             = FALSE;
	dcb.fInX              = FALSE;
	dcb.fErrorChar        = FALSE;
	dcb.fNull             = FALSE;
	dcb.fRtsControl       = RTS_CONTROL_ENABLE;
	dcb.fAbortOnError     = FALSE;
	step = "SetCommState";
	if (!SetCommState(port->handle, &dcb))
		goto fail;
	step = "SetCommTimeouts";
	if (!SetCommTimeouts(port->handle, &timeouts))
		goto fail;
	step = "SetCommMask";
	if (!SetCommMask(port->handle, EV_RXCHAR))
		goto fail;
	/* Driver queue sizes are a hint; a driver that refuses keeps its own. */
	SetupComm(port->handle, 4096, 4096);
	PurgeComm(port->handle, PURGE_RXABORT | PURGE_RXCLEAR | PURGE_TXABORT | PURGE_TXCLEAR);
	step = "CreateEvent";
	port->rx_ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
	port->ev_ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
	port->tx_ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
	if (!port->rx_ov.hEvent ||
	    !port->ev_ov.hEvent ||
	    !port->tx_ov.hEvent)
		goto fail;
	return (os_serial_t)(OS_WIN32_SERIAL_BASE + slot);

fail:
	fprintf(stderr, "cannot configure %s device '%s': %s: %s\n", label, path, step,
		os_error_text((int)GetLastError()));
	port_release(port);
	return OS_SERIAL_INVALID;
}

bool
os_serial_low_latency(os_serial_t fd)
{
	/* No portable API: USB adapters set their latency timer in the driver's settings. */
	(void)fd;
	return false;
}

bool
os_serial_rs485(os_serial_t fd, const os_rs485_t* rs)
{
	com_port_t*	port = port_get((uintptr_t)fd);
	DCB		dcb  = { .DCBlength = sizeof(DCB) };

	if (!port)
		return false;
	/* Toggle mode raises RTS while the driver sends and cannot delay or invert it. */
	if (rs->mode == RS485_KERNEL &&
	    (rs->rts_active_low ||
	     rs->delay_before_us ||
	     rs->delay_after_us))
		return false;
	if (!GetCommState(port->handle, &dcb))
		return false;
	dcb.fRtsControl = rs->mode == RS485_KERNEL ? RTS_CONTROL_TOGGLE : RTS_CONTROL_DISABLE;
	return SetCommState(port->handle, &dcb) != 0;
}

bool
os_serial_set_rts(os_serial_t fd, bool asserted)
{
	com_port_t* port = port_get((uintptr_t)fd);

	return port &&
	       EscapeCommFunction(port->handle, asserted ? SETRTS : CLRRTS) != 0;
}

s64
os_serial_tx_pending(os_serial_t fd)
{
	com_port_t*	port   = port_get((uintptr_t)fd);
	COMSTAT		stat   = { 0 };
	DWORD		errors = 0;

	if (!port ||
	    !ClearCommError(port->handle, &errors, &stat))
		return -1;
	return stat.cbOutQue;
}

bool
os_serial_drain(os_serial_t fd)
{
	com_port_t* port = port_get((uintptr_t)fd);

	return port &&
	       FlushFileBuffers(port->handle) != 0;
}

s64
os_serial_read(os_serial_t fd, void* buf, u32 len)
{
	com_port_t*	port = port_get((uintptr_t)fd);
	u32		n;

	if (!port)
	{
		SetLastError(ERROR_INVALID_HANDLE);
		return -1;
	}
	if (!rx_ready(port))
	{
		if (port->error)
			SetLastError(port->error);
		else
			WSASetLastError(WSAEWOULDBLOCK);
		return -1;
	}
	n = port->rx_len - port->rx_pos;
	if (n > len)
		n = len;
	memcpy(buf, port->rx + port->rx_pos, n);
	port->rx_pos += n;
	return n;
}

s64
os_serial_write(os_serial_t fd, const void* buf, u32 len)
{
	com_port_t*	port = port_get((uintptr_t)fd);
	u32		n    = len < COM_TX_SIZE ? len : COM_TX_SIZE;

	if (!port)
	{
		SetLastError(ERROR_INVALID_HANDLE);
		return -1;
	}
	if (!tx_idle(port) ||
	    port->error)
	{
		if (port->error)
			SetLastError(port->error);
		else
			WSASetLastError(WSAEWOULDBLOCK);
		return -1;
	}
	memcpy(port->tx, buf, n);
	ResetEvent(port->tx_ov.hEvent);
	if (!WriteFile(port->handle, port->tx, n, NULL, &port->tx_ov) &&
	    GetLastError() != ERROR_IO_PENDING)
	{
		port->error = GetLastError();
		return -1;
	}
	port->tx_pending = true;
	return n;
}

void
os_serial_close(os_serial_t fd)
{
	com_port_t*	port = port_get((uintptr_t)fd);
	DWORD		n;

	if (!port)
		return;
	/* Let the last reply leave the port before the wait is cancelled. */
	if (port->tx_pending)
		WaitForSingleObject(port->tx_ov.hEvent, COM_DRAIN_MS);
	if (port->ev_pending ||
	    port->tx_pending)
	{
		/* A zero mask completes a pending WaitCommEvent. */
		SetCommMask(port->handle, 0);
		CancelIoEx(port->handle, NULL);
		if (port->ev_pending)
			GetOverlappedResult(port->handle, &port->ev_ov, &n, TRUE);
		if (port->tx_pending)
			GetOverlappedResult(port->handle, &port->tx_ov, &n, TRUE);
	}
	port_release(port);
}
