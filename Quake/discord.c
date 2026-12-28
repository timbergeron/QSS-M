/*
Copyright (C) 2026 QSS-M contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#include "quakedef.h"
#include "q_ctype.h"
#include "mapshot.h"
#include "net_curl.h"
#include "json.h"
#include "net_ws.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#include <time.h>

/*
==============================================================================

	DISCORD IPC TRANSPORT

	Bounded, nonblocking local IPC to the Discord client: unix sockets on
	macOS/Linux, named pipes on Windows. Replies are only read for errors.

==============================================================================
*/

#define DISCORD_IPC_MAX_PAYLOAD (16 * 1024)
#define DISCORD_IPC_HEADER_SIZE 8
#define DISCORD_IPC_FRAME_SIZE (DISCORD_IPC_HEADER_SIZE + DISCORD_IPC_MAX_PAYLOAD)

enum
{
	DISCORD_IPC_OP_HANDSHAKE = 0,
	DISCORD_IPC_OP_FRAME = 1,
	DISCORD_IPC_OP_CLOSE = 2,
	DISCORD_IPC_OP_PING = 3,
	DISCORD_IPC_OP_PONG = 4
};

typedef enum
{
	DISCORD_IPC_DISCONNECTED,
	DISCORD_IPC_CONNECTING,
	DISCORD_IPC_HANDSHAKE,
	DISCORD_IPC_READY
} discord_ipc_state_t;

typedef struct
{
	discord_ipc_state_t state;
#ifdef _WIN32
	HANDLE pipe;
#else
	int fd;
#endif
	char application_id[32];
	byte read_buffer[DISCORD_IPC_FRAME_SIZE];
	size_t read_length;
	byte write_buffer[DISCORD_IPC_FRAME_SIZE];
	size_t write_length;
	size_t write_offset;
	byte pong_buffer[DISCORD_IPC_FRAME_SIZE];
	size_t pong_length;
	size_t pong_offset;
} discord_ipc_connection_t;

static discord_ipc_connection_t discord_ipc;

static qboolean DiscordPresence_HandleReply(uint32_t opcode, const byte *payload, size_t length);

static uint32_t DiscordIPC_ReadLE32(const byte *data)
{
	return (uint32_t)data[0] |
		((uint32_t)data[1] << 8) |
		((uint32_t)data[2] << 16) |
		((uint32_t)data[3] << 24);
}

static void DiscordIPC_WriteLE32(byte *data, uint32_t value)
{
	data[0] = (byte)(value & 0xff);
	data[1] = (byte)((value >> 8) & 0xff);
	data[2] = (byte)((value >> 16) & 0xff);
	data[3] = (byte)((value >> 24) & 0xff);
}

static qboolean DiscordIPC_BuildFrame(byte *buffer, size_t buffer_size,
	uint32_t opcode, const void *payload, size_t payload_length, size_t *frame_length)
{
	if (payload_length > DISCORD_IPC_MAX_PAYLOAD ||
		payload_length + DISCORD_IPC_HEADER_SIZE > buffer_size)
		return false;

	DiscordIPC_WriteLE32(buffer, opcode);
	DiscordIPC_WriteLE32(buffer + 4, (uint32_t)payload_length);
	if (payload_length)
		memcpy(buffer + DISCORD_IPC_HEADER_SIZE, payload, payload_length);
	*frame_length = DISCORD_IPC_HEADER_SIZE + payload_length;
	return true;
}

static qboolean DiscordIPC_QueueFrame(uint32_t opcode, const void *payload, size_t payload_length)
{
	if (discord_ipc.write_length || discord_ipc.pong_length)
		return false;

	discord_ipc.write_offset = 0;
	return DiscordIPC_BuildFrame(discord_ipc.write_buffer,
		sizeof(discord_ipc.write_buffer), opcode, payload, payload_length,
		&discord_ipc.write_length);
}

static void DiscordIPC_Disconnect(void)
{
#ifdef _WIN32
	if (discord_ipc.pipe && discord_ipc.pipe != INVALID_HANDLE_VALUE)
		CloseHandle(discord_ipc.pipe);
	discord_ipc.pipe = INVALID_HANDLE_VALUE;
#else
	if (discord_ipc.fd >= 0)
		close(discord_ipc.fd);
	discord_ipc.fd = -1;
#endif
	discord_ipc.state = DISCORD_IPC_DISCONNECTED;
	discord_ipc.read_length = 0;
	discord_ipc.write_length = 0;
	discord_ipc.write_offset = 0;
	discord_ipc.pong_length = 0;
	discord_ipc.pong_offset = 0;
}

static void DiscordIPC_Init(void)
{
	memset(&discord_ipc, 0, sizeof(discord_ipc));
#ifdef _WIN32
	discord_ipc.pipe = INVALID_HANDLE_VALUE;
#else
	discord_ipc.fd = -1;
#endif
}

static void DiscordIPC_Shutdown(void)
{
	DiscordIPC_Disconnect();
	memset(discord_ipc.application_id, 0, sizeof(discord_ipc.application_id));
}

static qboolean DiscordIPC_ApplicationIdValid(const char *application_id)
{
	const unsigned char *p = (const unsigned char *)application_id;

	if (!p || !*p)
		return false;
	for (; *p; ++p)
		if (*p < '0' || *p > '9')
			return false;
	return (size_t)(p - (const unsigned char *)application_id) < sizeof(discord_ipc.application_id);
}

static qboolean DiscordIPC_OnConnected(void)
{
	char handshake[96];
	int length;

	discord_ipc.state = DISCORD_IPC_HANDSHAKE;
	length = q_snprintf(handshake, sizeof(handshake),
		"{\"v\":1,\"client_id\":\"%s\"}", discord_ipc.application_id);
	if (length < 0 || (size_t)length >= sizeof(handshake) ||
		!DiscordIPC_QueueFrame(DISCORD_IPC_OP_HANDSHAKE, handshake, (size_t)length))
	{
		DiscordIPC_Disconnect();
		return false;
	}
	return true;
}

#ifdef _WIN32

static qboolean DiscordIPC_OpenPlatform(void)
{
	char pipe_name[64];
	DWORD mode;
	int i;

	for (i = 0; i < 10; ++i)
	{
		q_snprintf(pipe_name, sizeof(pipe_name), "\\\\?\\pipe\\discord-ipc-%d", i);
		discord_ipc.pipe = CreateFileA(pipe_name, GENERIC_READ | GENERIC_WRITE,
			0, NULL, OPEN_EXISTING, 0, NULL);
		if (discord_ipc.pipe == INVALID_HANDLE_VALUE)
			continue;

		mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
		if (!SetNamedPipeHandleState(discord_ipc.pipe, &mode, NULL, NULL))
		{
			CloseHandle(discord_ipc.pipe);
			discord_ipc.pipe = INVALID_HANDLE_VALUE;
			continue;
		}
		return DiscordIPC_OnConnected();
	}
	return false;
}

#else

static qboolean DiscordIPC_TryUnixPath(const char *path)
{
	struct sockaddr_un address;
	int flags;

	if (access(path, F_OK) != 0)
		return false;

	discord_ipc.fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (discord_ipc.fd < 0)
		return false;

	flags = fcntl(discord_ipc.fd, F_GETFL, 0);
	if (flags < 0 || fcntl(discord_ipc.fd, F_SETFL, flags | O_NONBLOCK) < 0)
	{
		close(discord_ipc.fd);
		discord_ipc.fd = -1;
		return false;
	}
#ifdef SO_NOSIGPIPE
	{
		int enabled = 1;
		setsockopt(discord_ipc.fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
	}
#endif

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	q_strlcpy(address.sun_path, path, sizeof(address.sun_path));
	if (connect(discord_ipc.fd, (struct sockaddr *)&address, sizeof(address)) == 0)
		return DiscordIPC_OnConnected();
	if (errno == EINPROGRESS || errno == EAGAIN)
	{
		discord_ipc.state = DISCORD_IPC_CONNECTING;
		return true;
	}

	close(discord_ipc.fd);
	discord_ipc.fd = -1;
	return false;
}

static qboolean DiscordIPC_TryUnixRoot(const char *root, const char *subdirectory)
{
	char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	size_t root_length;
	int i, length;

	if (!root || !root[0])
		return false;
	root_length = strlen(root);

	for (i = 0; i < 10; ++i)
	{
		if (subdirectory && subdirectory[0])
			length = q_snprintf(path, sizeof(path), "%s%s%s/discord-ipc-%d",
				root, root[root_length - 1] == '/' ? "" : "/", subdirectory, i);
		else
			length = q_snprintf(path, sizeof(path), "%s%sdiscord-ipc-%d",
				root, root[root_length - 1] == '/' ? "" : "/", i);
		if (length < 0 || (size_t)length >= sizeof(path))
			continue;
		if (DiscordIPC_TryUnixPath(path))
			return true;
	}
	return false;
}

static qboolean DiscordIPC_TryUnixRootVariants(const char *root)
{
	/* Where sandboxed Linux clients put their socket. */
	static const char *const subdirectories[] =
	{
		"app/com.discordapp.Discord",
		"app/com.discordapp.DiscordCanary",
		"app/com.discordapp.DiscordPTB",
		"app/dev.vencord.Vesktop",
		".flatpak/dev.vencord.Vesktop/xdg-run",
		"snap.discord",
		"snap.discord-canary",
		"snap.discord-ptb"
	};
	char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	size_t i;
	int length;

	if (!root || !root[0])
		return false;
	if (DiscordIPC_TryUnixRoot(root, NULL))
		return true;
	for (i = 0; i < Q_COUNTOF(subdirectories); ++i)
	{
		/* One check per client that isn't installed, not one per socket. */
		length = q_snprintf(path, sizeof(path), "%s/%s", root, subdirectories[i]);
		if (length < 0 || (size_t)length >= sizeof(path) || access(path, X_OK) != 0)
			continue;
		if (DiscordIPC_TryUnixRoot(root, subdirectories[i]))
			return true;
	}
	return false;
}

static qboolean DiscordIPC_OpenPlatform(void)
{
	const char *xdg_runtime = getenv("XDG_RUNTIME_DIR");
	const char *temporary;

	if (DiscordIPC_TryUnixRootVariants(xdg_runtime))
		return true;

	temporary = getenv("TMPDIR");
	if (DiscordIPC_TryUnixRootVariants(temporary))
		return true;
	temporary = getenv("TMP");
	if (DiscordIPC_TryUnixRootVariants(temporary))
		return true;
	temporary = getenv("TEMP");
	if (DiscordIPC_TryUnixRootVariants(temporary))
		return true;
	return DiscordIPC_TryUnixRootVariants("/tmp");
}

static qboolean DiscordIPC_FinishUnixConnect(void)
{
	struct pollfd descriptor;
	int error = 0;
	socklen_t error_length = sizeof(error);
	int result;

	descriptor.fd = discord_ipc.fd;
	descriptor.events = POLLOUT;
	descriptor.revents = 0;
	result = poll(&descriptor, 1, 0);
	if (result == 0)
		return false;
	if (result < 0)
	{
		if (errno == EINTR)
			return false;
		DiscordIPC_Disconnect();
		return false;
	}

	if (getsockopt(discord_ipc.fd, SOL_SOCKET, SO_ERROR, &error, &error_length) != 0)
	{
		DiscordIPC_Disconnect();
		return false;
	}
	if (error == EINPROGRESS || error == EALREADY)
		return false;
	if (error != 0)
	{
		DiscordIPC_Disconnect();
		return false;
	}
	return DiscordIPC_OnConnected();
}

#endif

static qboolean DiscordIPC_Connect(const char *application_id)
{
	DiscordIPC_Disconnect();
	if (!DiscordIPC_ApplicationIdValid(application_id))
		return false;

	q_strlcpy(discord_ipc.application_id, application_id, sizeof(discord_ipc.application_id));
	return DiscordIPC_OpenPlatform();
}

static qboolean DiscordIPC_WriteSome(byte *buffer, size_t length, size_t *offset)
{
#ifdef _WIN32
	DWORD written = 0;
	if (WriteFile(discord_ipc.pipe, buffer + *offset,
		(DWORD)(length - *offset), &written, NULL))
	{
		*offset += written;
		return true;
	}
	if (GetLastError() == ERROR_NO_DATA || GetLastError() == ERROR_PIPE_BUSY)
		return true;
#else
	ssize_t written;
	int flags = 0;
#ifdef MSG_NOSIGNAL
	flags |= MSG_NOSIGNAL;
#endif
	written = send(discord_ipc.fd, buffer + *offset, length - *offset, flags);
	if (written > 0)
	{
		*offset += (size_t)written;
		return true;
	}
	if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
		return true;
#endif
	DiscordIPC_Disconnect();
	return false;
}

static void DiscordIPC_FlushWrites(void)
{
	if (discord_ipc.write_length)
	{
		if (!DiscordIPC_WriteSome(discord_ipc.write_buffer,
			discord_ipc.write_length, &discord_ipc.write_offset))
			return;
		if (discord_ipc.write_offset == discord_ipc.write_length)
		{
			discord_ipc.write_length = 0;
			discord_ipc.write_offset = 0;
		}
	}

	if (!discord_ipc.write_length && discord_ipc.pong_length)
	{
		if (!DiscordIPC_WriteSome(discord_ipc.pong_buffer,
			discord_ipc.pong_length, &discord_ipc.pong_offset))
			return;
		if (discord_ipc.pong_offset == discord_ipc.pong_length)
		{
			discord_ipc.pong_length = 0;
			discord_ipc.pong_offset = 0;
		}
	}
}

static void DiscordIPC_ParseFrames(void)
{
	while (discord_ipc.read_length >= DISCORD_IPC_HEADER_SIZE)
	{
		uint32_t opcode = DiscordIPC_ReadLE32(discord_ipc.read_buffer);
		uint32_t payload_length = DiscordIPC_ReadLE32(discord_ipc.read_buffer + 4);
		size_t frame_length;

		if (payload_length > DISCORD_IPC_MAX_PAYLOAD)
		{
			DiscordIPC_Disconnect();
			return;
		}
		frame_length = DISCORD_IPC_HEADER_SIZE + (size_t)payload_length;
		if (discord_ipc.read_length < frame_length)
			return;

		if ((opcode == DISCORD_IPC_OP_CLOSE || opcode == DISCORD_IPC_OP_FRAME) &&
			!DiscordPresence_HandleReply(opcode,
				discord_ipc.read_buffer + DISCORD_IPC_HEADER_SIZE, payload_length) &&
			(opcode == DISCORD_IPC_OP_CLOSE || discord_ipc.state == DISCORD_IPC_HANDSHAKE))
		{
			DiscordIPC_Disconnect();
			return;
		}
		if (opcode == DISCORD_IPC_OP_PING)
		{
			if (discord_ipc.pong_length)
				return;
			discord_ipc.pong_offset = 0;
			if (!DiscordIPC_BuildFrame(discord_ipc.pong_buffer,
				sizeof(discord_ipc.pong_buffer), DISCORD_IPC_OP_PONG,
				discord_ipc.read_buffer + DISCORD_IPC_HEADER_SIZE,
				payload_length, &discord_ipc.pong_length))
			{
				DiscordIPC_Disconnect();
				return;
			}
		}
		else if (opcode == DISCORD_IPC_OP_FRAME &&
			discord_ipc.state == DISCORD_IPC_HANDSHAKE)
		{
			discord_ipc.state = DISCORD_IPC_READY;
		}

		discord_ipc.read_length -= frame_length;
		if (discord_ipc.read_length)
			memmove(discord_ipc.read_buffer,
				discord_ipc.read_buffer + frame_length, discord_ipc.read_length);
	}
}

static void DiscordIPC_ReadSome(void)
{
	size_t available_space;

	DiscordIPC_ParseFrames();
	if (discord_ipc.state == DISCORD_IPC_DISCONNECTED)
		return;
	available_space = sizeof(discord_ipc.read_buffer) - discord_ipc.read_length;
	if (!available_space)
	{
		DiscordIPC_Disconnect();
		return;
	}

#ifdef _WIN32
	{
		DWORD available = 0, received = 0;
		if (!PeekNamedPipe(discord_ipc.pipe, NULL, 0, NULL, &available, NULL))
		{
			DiscordIPC_Disconnect();
			return;
		}
		if (!available)
			return;
		if ((size_t)available > available_space)
			available = (DWORD)available_space;
		if (!ReadFile(discord_ipc.pipe, discord_ipc.read_buffer + discord_ipc.read_length,
			available, &received, NULL))
		{
			if (GetLastError() == ERROR_NO_DATA)
				return;
			DiscordIPC_Disconnect();
			return;
		}
		discord_ipc.read_length += received;
	}
#else
	{
		ssize_t received = recv(discord_ipc.fd,
			discord_ipc.read_buffer + discord_ipc.read_length, available_space, 0);
		if (received > 0)
			discord_ipc.read_length += (size_t)received;
		else if (received == 0)
		{
			DiscordIPC_Disconnect();
			return;
		}
		else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
		{
			DiscordIPC_Disconnect();
			return;
		}
	}
#endif
	DiscordIPC_ParseFrames();
}

static void DiscordIPC_Pump(void)
{
	if (discord_ipc.state == DISCORD_IPC_DISCONNECTED)
		return;
#ifndef _WIN32
	if (discord_ipc.state == DISCORD_IPC_CONNECTING)
	{
		DiscordIPC_FinishUnixConnect();
		if (discord_ipc.state == DISCORD_IPC_CONNECTING ||
			discord_ipc.state == DISCORD_IPC_DISCONNECTED)
			return;
	}
#endif

	DiscordIPC_FlushWrites();
	if (discord_ipc.state == DISCORD_IPC_DISCONNECTED)
		return;
	DiscordIPC_ReadSome();
	if (discord_ipc.state == DISCORD_IPC_DISCONNECTED)
		return;
	DiscordIPC_FlushWrites();
}

static qboolean DiscordIPC_IsOpen(void)
{
	return discord_ipc.state != DISCORD_IPC_DISCONNECTED;
}

static qboolean DiscordIPC_IsReady(void)
{
	return discord_ipc.state == DISCORD_IPC_READY;
}

static qboolean DiscordIPC_IsBusy(void)
{
	return discord_ipc.write_length != 0 || discord_ipc.pong_length != 0;
}

static qboolean DiscordIPC_SendJSON(const char *json, size_t length)
{
	if (discord_ipc.state != DISCORD_IPC_READY || !json)
		return false;
	return DiscordIPC_QueueFrame(DISCORD_IPC_OP_FRAME, json, length);
}

static unsigned int DiscordIPC_ProcessId(void)
{
#ifdef _WIN32
	return (unsigned int)GetCurrentProcessId();
#else
	return (unsigned int)getpid();
#endif
}

/*
==============================================================================

	DISCORD RICH PRESENCE

	Translates engine state into a presence snapshot and publishes it.

==============================================================================
*/

#ifndef QSSM_DISCORD_APP_ID
#define QSSM_DISCORD_APP_ID "1529568069301829783"
#endif
#ifndef QSSM_DISCORD_LARGE_IMAGE
#define QSSM_DISCORD_LARGE_IMAGE "qssm"
#endif
#ifndef QSSM_DISCORD_BUTTON_LABEL
#define QSSM_DISCORD_BUTTON_LABEL "Get QSS-M"
#endif
#ifndef QSSM_DISCORD_BUTTON_URL
#define QSSM_DISCORD_BUTTON_URL "https://qssm.quakeone.com"
#endif

#define DISCORD_PRESENCE_IPC_INTERVAL 0.05
#define DISCORD_PRESENCE_SNAPSHOT_INTERVAL 1.0
#define DISCORD_PRESENCE_SEND_INTERVAL 5.0
#define DISCORD_PRESENCE_RETRY_INITIAL 0.5
#define DISCORD_PRESENCE_RETRY_MAX 15.0
#define DISCORD_PRESENCE_HANDSHAKE_TIMEOUT 5.0
#define DISCORD_PRESENCE_CLEAR_TIMEOUT 1.0
/* The last activity stays up through a load this long: past it, "all" says
 * what it is waiting for and "connected" takes the activity down. */
#define DISCORD_PRESENCE_LOAD_GRACE_ALL 2.5
#define DISCORD_PRESENCE_LOAD_GRACE_CONNECTED 15.0
#define DISCORD_PRESENCE_LOAD_MAX_STEP 0.25
#define DISCORD_PRESENCE_UNFOCUSED_GRACE 20.0
/* A new map waits this long for its artwork, or the logo would go out first
 * and hold the artwork back for a whole send interval. */
#define DISCORD_PRESENCE_ARTWORK_WAIT 1.5
#define DISCORD_PRESENCE_ARTWORK_POLL 0.1

extern Uint64 maptime;
extern char lastmphost[NET_NAMELEN];

cvar_t cl_discord_presence = {"cl_discord_presence", "0", CVAR_ARCHIVE};

typedef enum
{
	DISCORD_PRESENCE_MENU,
	DISCORD_PRESENCE_CONNECTING,
	DISCORD_PRESENCE_DEMO,
	DISCORD_PRESENCE_SINGLE_PLAYER,
	DISCORD_PRESENCE_COOP,
	DISCORD_PRESENCE_MULTIPLAYER
} discord_presence_kind_t;

typedef struct
{
	char details[128];
	char state[128];
	char large_image[301];
	char large_text[128];
	char small_image[301];
	char small_text[128];
	int64_t start_timestamp;
	int party_size;	/* 0 for no party */
	int party_max;
} discord_presence_snapshot_t;

typedef struct
{
	char *buffer;
	size_t capacity;
	size_t length;
	qboolean valid;
} discord_json_writer_t;

typedef struct
{
	qboolean initialized;
	qboolean enabled;
	qboolean disabling;
	qboolean clear_queued;
	qboolean application_id_valid;
	qboolean warned_application_id;
	qboolean was_ready;
	qboolean hidden_cleared;
	qboolean rejected;
	qboolean loading;
	qboolean unfocused;
	double load_time;
	double last_frame;
	double unfocused_since;
	double artwork_deadline;
	char artwork_map[sizeof(cl.mapname)];
	discord_presence_kind_t last_kind;
	Uint64 last_maptime;
	double next_ipc_pump;
	double next_retry;
	double retry_delay;
	double connection_deadline;
	double clear_deadline;
	double next_snapshot;
	double next_send;
	uint64_t nonce;
	Uint64 timestamp_maptime;
	discord_presence_kind_t timestamp_kind;
	int64_t timestamp_start;
	discord_presence_snapshot_t sent;
	discord_presence_snapshot_t pending;
	char mod_detection_key[128];
	char mod_detection_description[128];
	qboolean mod_detection_cached;
	qboolean have_sent;
	qboolean have_pending;
} discord_presence_state_t;

static discord_presence_state_t discord_presence;

static discord_presence_mode_t DiscordPresence_GetMode(void)
{
	float value = cl_discord_presence.value;
	int mode;

	if (!isfinite(value) || value < DISCORD_PRESENCE_MODE_OFF ||
		value >= DISCORD_PRESENCE_MODE_COUNT)
		return DISCORD_PRESENCE_MODE_OFF;
	mode = (int)value;
	if (value != (float)mode)
		return DISCORD_PRESENCE_MODE_OFF;
	return (discord_presence_mode_t)mode;
}

static discord_presence_kind_t DiscordPresence_CurrentKind(void)
{
	/* The title screen's demo reel is still the main menu. */
	if (cls.state == ca_disconnected ||
		(cls.demoplayback && cls.demoreelplayback))
		return DISCORD_PRESENCE_MENU;
	if (cls.signon != SIGNONS)
		return DISCORD_PRESENCE_CONNECTING;
	if (cls.demoplayback)
		return DISCORD_PRESENCE_DEMO;
	if (cl.maxclients <= 1)
		return DISCORD_PRESENCE_SINGLE_PLAYER;
	if (cl.gametype == GAME_COOP)
		return DISCORD_PRESENCE_COOP;
	return DISCORD_PRESENCE_MULTIPLAYER;
}

static qboolean DiscordPresence_ModeAllowsKind(discord_presence_mode_t mode,
	discord_presence_kind_t kind)
{
	switch (mode)
	{
	case DISCORD_PRESENCE_MODE_ALL:
		return true;
	case DISCORD_PRESENCE_MODE_CONNECTED:
		return kind == DISCORD_PRESENCE_COOP ||
			kind == DISCORD_PRESENCE_MULTIPLAYER;
	default:
		return false;
	}
}

static qboolean DiscordPresence_ApplicationIdValid(void)
{
	const unsigned char *p = (const unsigned char *)QSSM_DISCORD_APP_ID;
	const unsigned char *start = p;
	size_t length;

	if (!*p)
		return false;
	for (; *p; ++p)
		if (*p < '0' || *p > '9')
			return false;
	length = (size_t)(p - start);
	return length >= 17 && length <= 20;
}

static void DiscordPresence_CopyASCII(char *destination, size_t destination_size,
	const char *source)
{
	size_t written = 0;

	if (!destination_size)
		return;
	if (!source)
		source = "";
	while (*source && written + 1 < destination_size)
	{
		unsigned char c = (unsigned char)*source++;
		if (c & 0x80)
			c &= 0x7f;
		if (c >= 32 && c < 127)
			destination[written++] = (char)c;
	}
	destination[written] = '\0';
}

/* Discord answers an activity or handshake it won't take with an ERROR event, or
 * closes the connection. Returns false if this is one of those. */
static qboolean DiscordPresence_HandleReply(uint32_t opcode, const byte *payload,
	size_t length)
{
	char *text = (char *)malloc(length + 1);
	json_t *json = NULL;
	const char *event, *message;
	const double *code;
	const jsonentry_t *root, *data;
	char clean[256];

	if (text)
	{
		memcpy(text, payload, length);
		text[length] = '\0';
		json = JSON_Parse(text);
		free(text);
	}
	root = json ? json->root : NULL; /* a close need not say why */

	event = JSON_FindString(root, "evt");
	discord_presence.rejected = opcode == DISCORD_IPC_OP_CLOSE ||
		(event && !strcmp(event, "ERROR"));
	if (discord_presence.rejected)
	{
		data = opcode == DISCORD_IPC_OP_CLOSE ? root :
			JSON_Find(root, "data", JSON_OBJECT);
		code = JSON_FindNumber(data, "code");
		message = JSON_FindString(data, "message");
		DiscordPresence_CopyASCII(clean, sizeof(clean), message);
		Con_DPrintf("Discord Presence %s: %s (%g)\n",
			opcode == DISCORD_IPC_OP_CLOSE ? "closed by Discord" : "request rejected",
			clean[0] ? clean : "no reason given", code ? *code : 0.0);
	}
	JSON_Free(json);
	return !discord_presence.rejected;
}

static void DiscordAlert_CleanText(char *destination, size_t destination_size,
	const char *source);

#define DISCORD_PRESENCE_MAX_MAP_TITLE 48

/* "The Bad Place (dm4)", or just "dm4" if the map has no title worth showing. */
static void DiscordPresence_BuildMapLabel(char *destination,
	size_t destination_size, const char *map)
{
	char title[DISCORD_PRESENCE_MAX_MAP_TITLE + 2];
	const char *source = cl.levelname;

	if (source[0] == '$')
		source = LOC_GetString(source);
	DiscordAlert_CleanText(title, sizeof(title), source);
	if (strlen(title) > DISCORD_PRESENCE_MAX_MAP_TITLE)
	{
		/* Credits often follow the title on lines of their own. */
		char line[sizeof(cl.levelname)];

		source += strspn(source, "\1\2 \t\r\n");
		q_strlcpy(line, source, sizeof(line));
		line[strcspn(line, "\r\n")] = '\0';
		DiscordAlert_CleanText(title, sizeof(title), line);
	}
	if (!title[0] || title[0] == '$' || !q_strcasecmp(title, map) ||
		strlen(title) > DISCORD_PRESENCE_MAX_MAP_TITLE)
		q_strlcpy(destination, map, destination_size);
	else
		q_snprintf(destination, destination_size, "%s (%s)", title, map);
}

static void DiscordPresence_BuildArtwork(discord_presence_snapshot_t *snapshot,
	discord_presence_kind_t kind, const char *map, const char *map_label)
{
	char gamedir[MAX_QPATH];
	char url[sizeof(snapshot->large_image)];

	q_strlcpy(snapshot->large_image, QSSM_DISCORD_LARGE_IMAGE,
		sizeof(snapshot->large_image));
	if (kind == DISCORD_PRESENCE_MENU || kind == DISCORD_PRESENCE_CONNECTING)
		return;
	Mapshot_CurrentGameDir(gamedir, sizeof(gamedir));
	if (!Mapshot_ResolveURL(map, gamedir, url, sizeof(url)))
		return;
	q_strlcpy(snapshot->large_image, url, sizeof(snapshot->large_image));
	DiscordPresence_CopyASCII(snapshot->large_text,
		sizeof(snapshot->large_text), map_label);
	q_strlcpy(snapshot->small_image, QSSM_DISCORD_LARGE_IMAGE,
		sizeof(snapshot->small_image));
	q_strlcpy(snapshot->small_text, "QSS-M", sizeof(snapshot->small_text));
}

/* True while a map that just started should wait for its artwork. */
static qboolean DiscordPresence_AwaitArtwork(double now, discord_presence_kind_t kind)
{
	char gamedir[MAX_QPATH];

	if (kind == DISCORD_PRESENCE_MENU || kind == DISCORD_PRESENCE_CONNECTING)
	{
		discord_presence.artwork_map[0] = '\0';
		return false;
	}
	if (strcmp(discord_presence.artwork_map, cl.mapname))
	{
		q_strlcpy(discord_presence.artwork_map, cl.mapname,
			sizeof(discord_presence.artwork_map));
		discord_presence.artwork_deadline = now + DISCORD_PRESENCE_ARTWORK_WAIT;
	}
	if (now >= discord_presence.artwork_deadline)
		return false;
	Mapshot_CurrentGameDir(gamedir, sizeof(gamedir));
	return Mapshot_URLPending(cl.mapname, gamedir);
}

static const char *Discord_ModeLabel(const char *mode)
{
	if (!q_strcasecmp(mode, "ctf"))
		return "Capture the Flag";
	if (!q_strcasecmp(mode, "dm") || !q_strcasecmp(mode, "ffa"))
		return "Deathmatch";
	if (!q_strcasecmp(mode, "arena"))
		return "Arena";
	if (!q_strcasecmp(mode, "wipeout"))
		return "Wipeout";
	if (!q_strcasecmp(mode, "dmm4") || !q_strcasecmp(mode, "ctfdmm4"))
		return "DMM4";
	if (!q_strcasecmp(mode, "ca") || !q_strcasecmp(mode, "clanarena"))
		return "Clan Arena";
	if (!q_strcasecmp(mode, "ra") || !q_strcasecmp(mode, "rocketarena") ||
		!q_strcasecmp(mode, "rocket_arena"))
		return "Rocket Arena";
	if (!q_strcasecmp(mode, "airshot"))
		return "Airshot";
	if (!q_strcasecmp(mode, "freezetag"))
		return "Freeze Tag";
	if (!q_strcasecmp(mode, "hh") || !q_strcasecmp(mode, "headhunter") ||
		!q_strcasecmp(mode, "headhunters"))
		return "Head Hunters";
	return NULL;
}

static const char *Discord_PlaymodeLabel(const char *playmode)
{
	if (!q_strcasecmp(playmode, "match"))
		return "Match";
	if (!q_strcasecmp(playmode, "pug"))
		return "PUG";
	if (!q_strcasecmp(playmode, "ffa"))
		return "FFA";
	if (!q_strcasecmp(playmode, "practice"))
		return "Practice";
	if (!q_strcasecmp(playmode, "normal") || !q_strcasecmp(playmode, "pub"))
		return "Public";
	return NULL;
}

static void DiscordPresence_CopyModCandidate(char *destination,
	size_t destination_size, const char *source)
{
	const char *start, *end, *p;
	size_t written = 0;

	if (!destination_size)
		return;
	destination[0] = '\0';
	if (!source)
		return;

	start = source;
	end = source + strlen(source);
	for (p = start; p < end; ++p)
		if (*p == ';')
			start = p + 1;
	for (p = start; p < end; ++p)
		if (*p == '/' || *p == '\\')
			start = p + 1;
	while (start < end && (unsigned char)*start <= ' ')
		++start;
	while (end > start && (unsigned char)end[-1] <= ' ')
		--end;

	while (start < end && written + 1 < destination_size)
	{
		unsigned char c = (unsigned char)*start++;
		if (c & 0x80)
			c &= 0x7f;
		if (c >= 32 && c < 127)
			destination[written++] = (char)c;
	}
	destination[written] = '\0';
}

static const char *DiscordPresence_KnownServerModLabel(const char *mod)
{
	if (!mod || !mod[0])
		return NULL;
	if (q_strcasestr(mod, "crmod"))
		return "CRMod 7";
	if (q_strcasestr(mod, "nqcrx") || !q_strcasecmp(mod, "crx"))
		return "ClanRing";
	if (!q_strcasecmp(mod, "crctf"))
		return "ClanRing CTF";
	return NULL;
}

static const char *DiscordPresence_KnownModLabel(const char *mod)
{
	const char *known = DiscordPresence_KnownServerModLabel(mod);

	if (known)
		return known;
	if (!mod || !mod[0])
		return NULL;
	if (!q_strcasecmp(mod, "hipnotic"))
		return "Scourge of Armagon";
	if (!q_strcasecmp(mod, "rogue"))
		return "Dissolution of Eternity";
	if (!q_strcasecmp(mod, "dopa"))
		return "Dimension of the Past";
	if (!q_strcasecmp(mod, "mg1"))
		return "Dimension of the Machine";
	if (!q_strcasecmp(mod, "ad"))
		return "Arcane Dimensions";
	if (!q_strcasecmp(mod, "quoth"))
		return "Quoth";
	return NULL;
}

/* Longest description the PAK signature table can produce is 46 chars
 * ("Mission Pack 2: Dissolution of Eternity - Rogue"), so every built-in
 * name clears this. Anything longer is a community descript.ion writing
 * prose rather than naming itself; see DiscordPresence_TryModCandidate. */
#define DISCORD_PRESENCE_MAX_MOD_LABEL 48

/* Detection reads up to 20 PAKs, so results are cached. The cache holds a
 * single entry, which is enough because DiscordPresence_BuildModLabel only
 * ever looks up the first *non-empty* candidate it finds - the key is stable
 * for a given gamedir and only turns over when the gamedir does, not once per
 * snapshot. Keep that property if you add candidates, or this starts hitting
 * the disk from the frame path. */
static const char *DiscordPresence_DetectedModLabel(const char *mod)
{
	char description[sizeof(discord_presence.mod_detection_description)];
	static unsigned int metadata_revision;
	unsigned int revision = M_ModMetadata_Revision();

	if (!discord_presence.mod_detection_cached ||
		metadata_revision != revision ||
		strcmp(discord_presence.mod_detection_key, mod))
	{
		metadata_revision = revision;
		discord_presence.mod_detection_cached = true;
		q_strlcpy(discord_presence.mod_detection_key, mod,
			sizeof(discord_presence.mod_detection_key));
		discord_presence.mod_detection_description[0] = '\0';

		if (COM_DetectGameDescription(mod, description, sizeof(description)))
			DiscordPresence_CopyASCII(
				discord_presence.mod_detection_description,
				sizeof(discord_presence.mod_detection_description),
				description);
	}

	return discord_presence.mod_detection_description[0] ?
		discord_presence.mod_detection_description : NULL;
}

static qboolean DiscordPresence_TryModCandidate(char *destination,
	size_t destination_size, const char *source)
{
	char candidate[128];
	const char *label;

	if (!destination_size)
		return false;
	DiscordPresence_CopyModCandidate(candidate, sizeof(candidate), source);
	if (!candidate[0] || !q_strcasecmp(candidate, GAMENAME) ||
		!q_strcasecmp(candidate, "qw"))
		return false;

	/* Detection first, so presence shows the same smart name as the Mods menu,
	 * including custom descript.ion names. Discord only gives us ~128 chars of
	 * "details" shared with the activity prefix and the multiplayer mode, and a
	 * blurb-length description would push the mode off the end - so overlong
	 * descriptions fall back to the curated name, then to the gamedir, instead
	 * of being truncated mid-sentence. The Mods menu keeps the full text. */
	label = DiscordPresence_DetectedModLabel(candidate);
	if (label && strlen(label) > DISCORD_PRESENCE_MAX_MOD_LABEL)
		label = NULL;
	if (!label)
		label = DiscordPresence_KnownModLabel(candidate);
	q_strlcpy(destination, label ? label : candidate, destination_size);
	return true;
}

static void DiscordPresence_BuildModLabel(char *destination,
	size_t destination_size)
{
	char mod[64] = "", modname[64] = "", gamedir[MAX_OSPATH] = "";
	const char *known;

	if (!destination_size)
		return;
	destination[0] = '\0';

	if (cls.state == ca_connected && !cls.demoreelplayback)
	{
		/* Prefer explicit server metadata and legacy runtime signatures. */
		Info_GetKey(cl.serverinfo, "mod", mod, sizeof(mod));
		Info_GetKey(cl.serverinfo, "modname", modname, sizeof(modname));

		known = DiscordPresence_KnownServerModLabel(modname);
		if (!known)
			known = DiscordPresence_KnownServerModLabel(mod);
		if (known)
		{
			q_strlcpy(destination, known, destination_size);
			return;
		}

		/* Classic/NQ CRx and hybrid/QE CRx are deliberately named differently.
		 * Note this switch must stay *after* the KnownServerModLabel checks
		 * above: cl_main.c sets modtype 1 for both CRx and CRMod servers
		 * (modname containing "crmod" also lands there), so it is the earlier
		 * "crmod" match that keeps CRMod out of the ClanRing case below.
		 * modtype 5 is FTE, an engine rather than a mod, so it falls through
		 * to gamedir detection. */
		switch (cl.modtype)
		{
		case 2:
			q_strlcpy(destination, "ClanRing CTF", destination_size);
			return;
		case 3:
			q_strlcpy(destination, "CRMod 7", destination_size);
			return;
		case 4:
			q_strlcpy(destination, "CRx", destination_size);
			return;
		case 6:
			q_strlcpy(destination, "RuneQuake", destination_size);
			return;
		default:
			break;
		}

		if (cl.modtype == 1)
		{
			q_strlcpy(destination, "ClanRing", destination_size);
			return;
		}
		if (DiscordPresence_TryModCandidate(destination, destination_size, modname) ||
			DiscordPresence_TryModCandidate(destination, destination_size, mod))
			return;

		Info_GetKey(cl.serverinfo, "*gamedir", gamedir, sizeof(gamedir));
		if (DiscordPresence_TryModCandidate(destination, destination_size, gamedir) ||
			DiscordPresence_TryModCandidate(destination, destination_size,
				cl.server_gamedir))
			return;
	}

	/* Local search paths cover single-player, demos, and older servers. */
	if (DiscordPresence_TryModCandidate(destination, destination_size,
		COM_GetGameNames(false)))
		return;
	DiscordPresence_TryModCandidate(destination, destination_size,
		COM_SkipPath(com_gamedir));
}

static void DiscordPresence_SetDetails(discord_presence_snapshot_t *snapshot,
	const char *activity, const char *mod_label)
{
	if (mod_label[0])
		q_snprintf(snapshot->details, sizeof(snapshot->details), "%s - %s",
			activity, mod_label);
	else
		q_strlcpy(snapshot->details, activity, sizeof(snapshot->details));
}

/* Discord shows this after the state line, as "(5 of 16)". It rejects the whole
 * activity if the size is 0, as when everyone is spectating, or over the max. */
static void DiscordPresence_AddPlayerCount(discord_presence_snapshot_t *snapshot)
{
	int players = CL_CountPlayers(NULL);

	if (players < 1 || cl.maxclients <= 1 || players > cl.maxclients)
		return;
	snapshot->party_size = players;
	snapshot->party_max = cl.maxclients;
}

/* Appends " @ <server>" to the details line, as the name the window title uses.
 * Servers on this machine or a private network are left out: their address is
 * no use to anyone else, and says something about the player's network. */
static void DiscordPresence_AddServerAddress(discord_presence_snapshot_t *snapshot)
{
	char address[MAX_SERVER_ADDRESS_LEN], display[MAX_SERVER_ADDRESS_LEN];
	char details[sizeof(snapshot->details)];
	const char *resolved, *source;
	net_endpoint_t endpoint;

	if (sv.active)
		return;
	resolved = cls.netcon ? NET_QSocketGetResolvedAddressString(cls.netcon) : "";
	if (NET_ParseEndpoint(resolved, net_hostport, &endpoint) &&
		!NET_EndpointIsPublic(&endpoint))
		return;

	source = lastmphost[0] ? lastmphost : resolved;
	source += NET_WebSocketSchemeLength(source, NULL);
	q_strlcpy(address, source, sizeof(address));
	address[strcspn(address, "/?#")] = '\0';	/* a URL's path isn't for sharing */
	if (!NET_ParseEndpoint(address, net_hostport, &endpoint) ||
		!NET_EndpointIsPublic(&endpoint))
		return;
	NET_HostnameCache_FormatDisplay(address, net_hostport, display, sizeof(display));

	DiscordPresence_CopyASCII(address, sizeof(address), display);
	q_strlcpy(details, snapshot->details, sizeof(details));
	q_snprintf(snapshot->details, sizeof(snapshot->details), "%s @ %s",
		details, address);
}

static int64_t DiscordPresence_MapStartTimestamp(discord_presence_kind_t kind)
{
	if (discord_presence.timestamp_maptime != maptime ||
		discord_presence.timestamp_kind != kind || !discord_presence.timestamp_start)
	{
		Uint64 now_ticks = SDL_GetTicks();
		uint64_t elapsed = (maptime && now_ticks >= maptime) ?
			(uint64_t)((now_ticks - maptime) / 1000) : 0;
		int64_t wall_time = (int64_t)time(NULL);

		if (elapsed > (uint64_t)wall_time)
			elapsed = 0;
		discord_presence.timestamp_maptime = maptime;
		discord_presence.timestamp_kind = kind;
		discord_presence.timestamp_start = wall_time - (int64_t)elapsed;
	}
	return discord_presence.timestamp_start;
}

static void DiscordPresence_BuildMultiplayer(discord_presence_snapshot_t *snapshot,
	const char *map, const char *mod_label)
{
	char mode[32] = "", gametype[32] = "", playmode[32] = "";
	const char *mode_label, *playmode_label;
	qboolean spectating;

	Info_GetKey(cl.serverinfo, "mode", mode, sizeof(mode));
	Info_GetKey(cl.serverinfo, "gametype", gametype, sizeof(gametype));
	Info_GetKey(cl.serverinfo, "playmode", playmode, sizeof(playmode));

	mode_label = Discord_ModeLabel(mode[0] ? mode : gametype);
	playmode_label = Discord_PlaymodeLabel(playmode);
	spectating = CL_UserinfoSpectating(CL_GetSafeRealViewEntityUserinfo());

	if (mod_label[0] && mode_label)
		q_snprintf(snapshot->details, sizeof(snapshot->details), "%s - %s", mod_label, mode_label);
	else if (mod_label[0] && !mod_label[1]) /* too short for Discord alone */
		q_snprintf(snapshot->details, sizeof(snapshot->details), "Multiplayer - %s", mod_label);
	else if (mod_label[0])
		q_strlcpy(snapshot->details, mod_label, sizeof(snapshot->details));
	else if (mode_label)
		q_snprintf(snapshot->details, sizeof(snapshot->details), "Multiplayer - %s", mode_label);
	else
		q_strlcpy(snapshot->details, "Multiplayer", sizeof(snapshot->details));

	if (spectating && playmode_label)
		q_snprintf(snapshot->state, sizeof(snapshot->state), "Spectating - %s - %s", map, playmode_label);
	else if (spectating)
		q_snprintf(snapshot->state, sizeof(snapshot->state), "Spectating - %s", map);
	else if (playmode_label)
		q_snprintf(snapshot->state, sizeof(snapshot->state), "%s - %s", map, playmode_label);
	else
		q_strlcpy(snapshot->state, map, sizeof(snapshot->state));
}

/* Runs every frame, connected to Discord or not, to time how long the game has
 * been loading and out of focus. Input focus is the deciding signal: a window in
 * the background can keep mouse focus while the cursor hovers over it. */
static void DiscordPresence_UpdateTimers(double now, discord_presence_kind_t kind)
{
	qboolean loading = kind == DISCORD_PRESENCE_CONNECTING;
	qboolean unfocused = VID_IsMinimized() || !VID_HasInputFocus();

	/* Reading a map blocks for seconds and then takes a few frames to finish
	 * signing on, so count frames that ran rather than time that passed. */
	if (!loading || !discord_presence.loading)
		discord_presence.load_time = 0;
	else
		discord_presence.load_time += CLAMP(0.0, now - discord_presence.last_frame,
			DISCORD_PRESENCE_LOAD_MAX_STEP);
	discord_presence.loading = loading;
	discord_presence.last_frame = now;

	if (unfocused && !discord_presence.unfocused)
		discord_presence.unfocused_since = now;
	discord_presence.unfocused = unfocused;

	/* What was waiting to be sent is about the last map, or the last server. It
	 * would only use up the send interval that the new one needs. */
	if (kind != discord_presence.last_kind || maptime != discord_presence.last_maptime)
	{
		discord_presence.last_kind = kind;
		discord_presence.last_maptime = maptime;
		discord_presence.have_pending = false;
		discord_presence.next_snapshot = 0;
	}
}

/* True while the last activity should stay up through a load. */
static qboolean DiscordPresence_HoldForLoad(discord_presence_mode_t mode)
{
	if (!discord_presence.loading)
		return false;
	if (mode == DISCORD_PRESENCE_MODE_ALL)
		return discord_presence.load_time < DISCORD_PRESENCE_LOAD_GRACE_ALL;

	/* Leaving a server for a demo or single player is not a map change. */
	return mode == DISCORD_PRESENCE_MODE_CONNECTED && discord_presence.enabled &&
		!cls.demoplayback && !(sv.active && svs.maxclients <= 1) &&
		discord_presence.load_time < DISCORD_PRESENCE_LOAD_GRACE_CONNECTED;
}

/* Out of focus for long enough to count as away, rather than a quick look at
 * another window (often Discord itself). */
static qboolean DiscordPresence_Away(double now)
{
	return discord_presence.unfocused && now - discord_presence.unfocused_since >=
		DISCORD_PRESENCE_UNFOCUSED_GRACE;
}

/* True when the local player is typing a chat message. Reuses the same "chat"
 * userinfo flag the engine broadcasts so other players see the typing status -
 * CIF_CHAT means typing, CIF_AFK is the separate alt-tab flag handled via window
 * focus, so an exact CIF_CHAT match keeps the two states distinct. */
static qboolean DiscordPresence_LocalPlayerTyping(void)
{
	char chat[8];

	if (cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback ||
		cl.maxclients <= 1)
		return false;
	Info_GetKey(cls.userinfo, "chat", chat, sizeof(chat));
	return atoi(chat) == CIF_CHAT;
}

/* Appends a bracketed status marker (e.g. "[Away]", "[Typing]") to the
 * state line. Baked into the snapshot before the Frame memcmp so the marker
 * appears/disappears like any other state change. */
static void DiscordPresence_AppendStateMarker(discord_presence_snapshot_t *snapshot,
	const char *marker)
{
	char text[sizeof(snapshot->state)];

	if (snapshot->state[0])
	{
		q_strlcpy(text, snapshot->state, sizeof(text));
		q_snprintf(snapshot->state, sizeof(snapshot->state), "%s - %s", text, marker);
	}
	else
		q_strlcpy(snapshot->state, marker, sizeof(snapshot->state));
}

static void DiscordPresence_BuildSnapshot(discord_presence_snapshot_t *snapshot)
{
	discord_presence_kind_t kind = DiscordPresence_CurrentKind();
	char map[sizeof(cl.mapname)];
	char map_label[128];
	char mod_label[128];

	memset(snapshot, 0, sizeof(*snapshot));
	DiscordPresence_CopyASCII(map, sizeof(map), cl.mapname);
	DiscordPresence_BuildModLabel(mod_label, sizeof(mod_label));
	DiscordPresence_BuildMapLabel(map_label, sizeof(map_label), map);
	DiscordPresence_BuildArtwork(snapshot, kind, map, map_label);
	if (!map[0] || !map[1])
	{
		/* Discord rejects text of a single character. */
		if (map[0] && !strcmp(map, map_label))
			q_snprintf(map_label, sizeof(map_label), "Map %s", map);
		else if (!map[0])
			q_strlcpy(map_label, "Unknown map", sizeof(map_label));
		q_strlcpy(map, map_label, sizeof(map));
		if (snapshot->large_text[0])
			q_strlcpy(snapshot->large_text, map_label, sizeof(snapshot->large_text));
	}

	if (kind == DISCORD_PRESENCE_MENU || kind == DISCORD_PRESENCE_CONNECTING)
	{
		DiscordPresence_SetDetails(snapshot,
			kind == DISCORD_PRESENCE_MENU ? "Main Menu" :
			(sv.active || cls.demoplayback) ? "Loading" : "Connecting", mod_label);
		discord_presence.timestamp_start = 0;
		discord_presence.timestamp_maptime = 0;
		return;
	}
	if (kind == DISCORD_PRESENCE_DEMO)
	{
		DiscordPresence_SetDetails(snapshot, "Watching a Demo", mod_label);
		q_strlcpy(snapshot->state, map_label, sizeof(snapshot->state));
	}
	else if (kind == DISCORD_PRESENCE_SINGLE_PLAYER)
	{
		DiscordPresence_SetDetails(snapshot, "Single Player", mod_label);
		q_strlcpy(snapshot->state, map_label, sizeof(snapshot->state));
	}
	else if (kind == DISCORD_PRESENCE_COOP)
	{
		DiscordPresence_SetDetails(snapshot, "Co-op", mod_label);
		q_strlcpy(snapshot->state, map_label, sizeof(snapshot->state));
		DiscordPresence_AddPlayerCount(snapshot);
		DiscordPresence_AddServerAddress(snapshot);
	}
	else
	{
		DiscordPresence_BuildMultiplayer(snapshot, map, mod_label);
		DiscordPresence_AddPlayerCount(snapshot);
		DiscordPresence_AddServerAddress(snapshot);
	}
	if (!cls.demoplayback && cl.intermission)
		q_snprintf(snapshot->state, sizeof(snapshot->state),
			"Intermission - %s",
			kind == DISCORD_PRESENCE_MULTIPLAYER ? map : map_label);

	snapshot->start_timestamp = DiscordPresence_MapStartTimestamp(kind);
}

static void DiscordJSON_Init(discord_json_writer_t *writer, char *buffer, size_t capacity)
{
	writer->buffer = buffer;
	writer->capacity = capacity;
	writer->length = 0;
	writer->valid = capacity > 0;
	if (capacity)
		buffer[0] = '\0';
}

static void DiscordJSON_AppendBytes(discord_json_writer_t *writer,
	const char *data, size_t length)
{
	if (!writer->valid || length > writer->capacity - writer->length - 1)
	{
		writer->valid = false;
		return;
	}
	memcpy(writer->buffer + writer->length, data, length);
	writer->length += length;
	writer->buffer[writer->length] = '\0';
}

static void DiscordJSON_Append(discord_json_writer_t *writer, const char *text)
{
	DiscordJSON_AppendBytes(writer, text, strlen(text));
}

static void DiscordJSON_AppendString(discord_json_writer_t *writer, const char *text)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *p = (const unsigned char *)text;

	DiscordJSON_Append(writer, "\"");
	while (writer->valid && *p)
	{
		char escaped[6];
		unsigned char c = *p++;

		if (c == '"' || c == '\\')
		{
			escaped[0] = '\\';
			escaped[1] = (char)c;
			DiscordJSON_AppendBytes(writer, escaped, 2);
		}
		else if (c >= 32 && c < 127)
		{
			escaped[0] = (char)c;
			DiscordJSON_AppendBytes(writer, escaped, 1);
		}
		else
		{
			escaped[0] = '\\';
			escaped[1] = 'u';
			escaped[2] = '0';
			escaped[3] = '0';
			escaped[4] = hex[(c >> 4) & 0xf];
			escaped[5] = hex[c & 0xf];
			DiscordJSON_AppendBytes(writer, escaped, sizeof(escaped));
		}
	}
	DiscordJSON_Append(writer, "\"");
}

static qboolean DiscordPresence_BuildJSON(const discord_presence_snapshot_t *snapshot,
	char *json, size_t json_size, size_t *json_length)
{
	discord_json_writer_t writer;
	char number[64];

	DiscordJSON_Init(&writer, json, json_size);
	DiscordJSON_Append(&writer, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":");
	q_snprintf(number, sizeof(number), "%u", DiscordIPC_ProcessId());
	DiscordJSON_Append(&writer, number);
	DiscordJSON_Append(&writer, ",\"activity\":{\"details\":");
	DiscordJSON_AppendString(&writer, snapshot->details);
	if (snapshot->state[0])
	{
		DiscordJSON_Append(&writer, ",\"state\":");
		DiscordJSON_AppendString(&writer, snapshot->state);
	}
	if (snapshot->start_timestamp > 0)
	{
		DiscordJSON_Append(&writer, ",\"timestamps\":{\"start\":");
		q_snprintf(number, sizeof(number), "%lld", (long long)snapshot->start_timestamp);
		DiscordJSON_Append(&writer, number);
		DiscordJSON_Append(&writer, "}");
	}
	if (snapshot->party_size > 0)
	{
		q_snprintf(number, sizeof(number), ",\"party\":{\"size\":[%d,%d]}",
			snapshot->party_size, snapshot->party_max);
		DiscordJSON_Append(&writer, number);
	}
	DiscordJSON_Append(&writer, ",\"assets\":{\"large_image\":");
	DiscordJSON_AppendString(&writer, snapshot->large_image);
	if (snapshot->large_text[0])
	{
		DiscordJSON_Append(&writer, ",\"large_text\":");
		DiscordJSON_AppendString(&writer, snapshot->large_text);
	}
	if (snapshot->small_image[0])
	{
		DiscordJSON_Append(&writer, ",\"small_image\":");
		DiscordJSON_AppendString(&writer, snapshot->small_image);
		if (snapshot->small_text[0])
		{
			DiscordJSON_Append(&writer, ",\"small_text\":");
			DiscordJSON_AppendString(&writer, snapshot->small_text);
		}
	}
	DiscordJSON_Append(&writer, "}");
	DiscordJSON_Append(&writer, ",\"buttons\":[{\"label\":");
	DiscordJSON_AppendString(&writer, QSSM_DISCORD_BUTTON_LABEL);
	DiscordJSON_Append(&writer, ",\"url\":");
	DiscordJSON_AppendString(&writer, QSSM_DISCORD_BUTTON_URL);
	DiscordJSON_Append(&writer, "}]");
	DiscordJSON_Append(&writer, "}},\"nonce\":");
	q_snprintf(number, sizeof(number), "%llu", (unsigned long long)++discord_presence.nonce);
	DiscordJSON_AppendString(&writer, number);
	DiscordJSON_Append(&writer, "}");

	if (!writer.valid)
		return false;
	*json_length = writer.length;
	return true;
}

static qboolean DiscordPresence_BuildClearJSON(char *json, size_t json_size,
	size_t *json_length)
{
	int length = q_snprintf(json, json_size,
		"{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%u,\"activity\":null},"
		"\"nonce\":\"%llu\"}", DiscordIPC_ProcessId(),
		(unsigned long long)++discord_presence.nonce);

	if (length < 0 || (size_t)length >= json_size)
		return false;
	*json_length = (size_t)length;
	return true;
}

static void DiscordPresence_ScheduleRetry(double now)
{
	DiscordIPC_Disconnect();
	discord_presence.was_ready = false;
	discord_presence.rejected = false;
	discord_presence.artwork_map[0] = '\0';
	discord_presence.have_sent = false;
	discord_presence.have_pending = false;
	discord_presence.next_snapshot = 0;
	discord_presence.connection_deadline = 0;
	discord_presence.next_retry = now + discord_presence.retry_delay;
	discord_presence.retry_delay = q_min(discord_presence.retry_delay * 2.0,
		DISCORD_PRESENCE_RETRY_MAX);
}

static void DiscordPresence_FinishDisable(void)
{
	DiscordIPC_Disconnect();
	discord_presence.enabled = false;
	discord_presence.rejected = false;
	discord_presence.artwork_map[0] = '\0';
	discord_presence.disabling = false;
	discord_presence.clear_queued = false;
	discord_presence.was_ready = false;
	discord_presence.have_sent = false;
	discord_presence.have_pending = false;
	discord_presence.next_retry = 0;
	discord_presence.retry_delay = DISCORD_PRESENCE_RETRY_INITIAL;
	discord_presence.connection_deadline = 0;
	discord_presence.clear_deadline = 0;
	discord_presence.next_snapshot = 0;
	discord_presence.timestamp_start = 0;
	discord_presence.timestamp_maptime = 0;
}

static void DiscordPresence_BeginDisable(double now)
{
	discord_presence.enabled = false;
	discord_presence.have_pending = false;
	discord_presence.connection_deadline = 0;
	if (!DiscordIPC_IsReady())
	{
		DiscordPresence_FinishDisable();
		return;
	}
	discord_presence.disabling = true;
	discord_presence.clear_queued = false;
	discord_presence.clear_deadline = now + DISCORD_PRESENCE_CLEAR_TIMEOUT;
}

static void DiscordPresence_DriveDisable(double now)
{
	char json[256];
	size_t json_length;

	if (!discord_presence.disabling)
		return;
	if (!DiscordIPC_IsReady() || now >= discord_presence.clear_deadline)
	{
		DiscordPresence_FinishDisable();
		return;
	}

	DiscordIPC_Pump();
	if (!DiscordIPC_IsReady())
	{
		DiscordPresence_FinishDisable();
		return;
	}
	if (!discord_presence.clear_queued && !DiscordIPC_IsBusy())
	{
		if (!DiscordPresence_BuildClearJSON(json, sizeof(json), &json_length) ||
			!DiscordIPC_SendJSON(json, json_length))
		{
			DiscordPresence_FinishDisable();
			return;
		}
		discord_presence.clear_queued = true;
		discord_presence.next_send = now + DISCORD_PRESENCE_SEND_INTERVAL;
	}
	if (discord_presence.clear_queued)
	{
		DiscordIPC_Pump();
		if (!DiscordIPC_IsBusy())
			DiscordPresence_FinishDisable();
	}
}

/*
===============
DiscordPresence_Completion_f -- woods #iwtabcomplete
===============
*/
static void DiscordPresence_Completion_f(cvar_t* cvar, const char* partial)
{
	static const struct
	{
		const char* value;
		const char* type;
	} modes[] =
	{
		{ "0", "off" },
		{ "1", "all" },
		{ "2", "connected" },
	};
	size_t i;

	(void)cvar;

	if (Cmd_Argc() != 2)
		return;

	for (i = 0; i < Q_COUNTOF(modes); i++)
		Con_AddToTabList(modes[i].value, partial, modes[i].type, NULL);
}

static void DiscordPresence_Init(void)
{
	memset(&discord_presence, 0, sizeof(discord_presence));
	discord_presence.retry_delay = DISCORD_PRESENCE_RETRY_INITIAL;
	discord_presence.application_id_valid = DiscordPresence_ApplicationIdValid();
	DiscordIPC_Init();
	discord_presence.initialized = true;
}

static void DiscordPresence_Shutdown(void)
{
	if (!discord_presence.initialized)
		return;
	if (discord_presence.enabled)
		DiscordPresence_BeginDisable(realtime);
	DiscordPresence_DriveDisable(realtime);
	DiscordIPC_Shutdown();
	memset(&discord_presence, 0, sizeof(discord_presence));
}

static void DiscordPresence_Frame(void)
{
	double now;
	qboolean away, hold;
	discord_presence_mode_t mode;
	discord_presence_kind_t kind;

	if (!discord_presence.initialized)
		return;
	now = realtime;
	kind = DiscordPresence_CurrentKind();
	DiscordPresence_UpdateTimers(now, kind);
	if (discord_presence.disabling)
	{
		DiscordPresence_DriveDisable(now);
		if (discord_presence.disabling)
			return;
	}
	mode = DiscordPresence_GetMode();
	hold = DiscordPresence_HoldForLoad(mode);
	if (cls.state == ca_dedicated ||
		(!hold && !DiscordPresence_ModeAllowsKind(mode, kind)))
	{
		if (discord_presence.enabled)
		{
			DiscordPresence_BeginDisable(now);
			DiscordPresence_DriveDisable(now);
		}
		return;
	}
	if (!discord_presence.application_id_valid)
	{
		if (!discord_presence.warned_application_id)
		{
			Con_Printf("Discord Presence unavailable: this build has no valid application ID\n");
			discord_presence.warned_application_id = true;
		}
		return;
	}

	if (!discord_presence.enabled)
	{
		discord_presence.enabled = true;
		discord_presence.next_retry = now;
		discord_presence.retry_delay = DISCORD_PRESENCE_RETRY_INITIAL;
	}

	if (!DiscordIPC_IsOpen())
	{
		if (now < discord_presence.next_retry)
			return;
		if (!DiscordIPC_Connect(QSSM_DISCORD_APP_ID))
		{
			DiscordPresence_ScheduleRetry(now);
			return;
		}
		discord_presence.next_ipc_pump = now;
		discord_presence.connection_deadline =
			now + DISCORD_PRESENCE_HANDSHAKE_TIMEOUT;
	}

	if (now < discord_presence.next_ipc_pump)
	{
		if (!DiscordIPC_IsReady() && discord_presence.connection_deadline &&
			now >= discord_presence.connection_deadline)
			DiscordPresence_ScheduleRetry(now);
		return;
	}
	discord_presence.next_ipc_pump = now + DISCORD_PRESENCE_IPC_INTERVAL;
	DiscordIPC_Pump();
	if (!DiscordIPC_IsOpen())
	{
		DiscordPresence_ScheduleRetry(now);
		return;
	}
	if (!DiscordIPC_IsReady())
	{
		if (discord_presence.connection_deadline &&
			now >= discord_presence.connection_deadline)
			DiscordPresence_ScheduleRetry(now);
		return;
	}
	discord_presence.connection_deadline = 0;

	if (!discord_presence.was_ready)
	{
		discord_presence.was_ready = true;
		discord_presence.retry_delay = DISCORD_PRESENCE_RETRY_INITIAL;
		discord_presence.next_snapshot = 0;
		discord_presence.next_send = 0;
		discord_presence.have_sent = false;
		discord_presence.hidden_cleared = false;
		Con_DPrintf("Discord Presence connected\n");
	}

	away = DiscordPresence_Away(now);

	/* While away the two modes diverge: "connected" clears the activity so
	 * nothing shows (idling with the socket kept open until focus returns),
	 * while "all" keeps it visible with a marker applied below. */
	if (away && mode == DISCORD_PRESENCE_MODE_CONNECTED)
	{
		if (!discord_presence.hidden_cleared && now >= discord_presence.next_send &&
			!DiscordIPC_IsBusy())
		{
			char json[256];
			size_t json_length;

			if (DiscordPresence_BuildClearJSON(json, sizeof(json), &json_length) &&
				DiscordIPC_SendJSON(json, json_length))
			{
				discord_presence.hidden_cleared = true;
				discord_presence.next_send = now + DISCORD_PRESENCE_SEND_INTERVAL;
				discord_presence.have_sent = false;
				discord_presence.have_pending = false;
			}
		}
		return;
	}
	if (discord_presence.hidden_cleared)
	{
		/* Focus regained (or switched to "all" mode): force the live activity to
		 * be rebuilt and resent. */
		discord_presence.hidden_cleared = false;
		discord_presence.next_snapshot = 0;
		discord_presence.have_sent = false;
		discord_presence.have_pending = false;
	}

	if (!hold && now >= discord_presence.next_snapshot)
	{
		discord_presence_snapshot_t snapshot;

		discord_presence.next_snapshot = now + DISCORD_PRESENCE_SNAPSHOT_INTERVAL;
		DiscordPresence_BuildSnapshot(&snapshot);
		if (away)
			DiscordPresence_AppendStateMarker(&snapshot,
				VID_IsMinimized() ? "[Minimized]" : "[Away]");
		else if (!discord_presence.unfocused && DiscordPresence_LocalPlayerTyping())
			DiscordPresence_AppendStateMarker(&snapshot, "[Typing]");
		/* Building the snapshot started the lookup, if there was one to do. */
		if (DiscordPresence_AwaitArtwork(now, kind))
		{
			discord_presence.next_snapshot = now + DISCORD_PRESENCE_ARTWORK_POLL;
			discord_presence.have_pending = false;
			return;
		}
		if (!discord_presence.have_sent ||
			memcmp(&snapshot, &discord_presence.sent, sizeof(snapshot)))
		{
			discord_presence.pending = snapshot;
			discord_presence.have_pending = true;
		}
		else
			discord_presence.have_pending = false;
	}

	if (!hold && discord_presence.have_pending && now >= discord_presence.next_send &&
		!DiscordIPC_IsBusy())
	{
		char json[2048];
		size_t json_length;

		if (!DiscordPresence_BuildJSON(&discord_presence.pending,
			json, sizeof(json), &json_length))
		{
			Con_DWarning("Discord Presence payload exceeded its fixed buffer\n");
			discord_presence.have_pending = false;
			return;
		}
		if (DiscordIPC_SendJSON(json, json_length))
		{
			discord_presence.sent = discord_presence.pending;
			discord_presence.have_sent = true;
			discord_presence.have_pending = false;
			discord_presence.next_send = now + DISCORD_PRESENCE_SEND_INTERVAL;
		}
	}
}

discord_presence_status_t Discord_PresenceStatus(void)
{
	if (DiscordPresence_GetMode() == DISCORD_PRESENCE_MODE_OFF ||
		!discord_presence.application_id_valid)
		return DISCORD_PRESENCE_STATUS_OFF;
	if (!discord_presence.enabled) /* "all" starts on the next frame */
		return DiscordPresence_GetMode() == DISCORD_PRESENCE_MODE_ALL ?
			DISCORD_PRESENCE_STATUS_CONNECTING : DISCORD_PRESENCE_STATUS_IDLE;
	if (DiscordIPC_IsReady())
		return discord_presence.rejected ? DISCORD_PRESENCE_STATUS_REJECTED :
			DISCORD_PRESENCE_STATUS_CONNECTED;
	return DiscordIPC_IsOpen() ? DISCORD_PRESENCE_STATUS_CONNECTING :
		DISCORD_PRESENCE_STATUS_NOT_FOUND;
}

/*
==============================================================================

	DISCORD WEBHOOK ALERTS

==============================================================================
*/

cvar_t con_notifydiscord = {"con_notifydiscord", "", CVAR_ARCHIVE}; // woods #discord
cvar_t con_notifydiscord_joins = {"con_notifydiscord_joins", "0", CVAR_ARCHIVE}; // woods #playerbadge

// woods #discord
#define DISCORD_PAYLOAD_MAX 8192
#define DISCORD_WEBHOOK_URL_MAX 256
#define DISCORD_WEBHOOK_REQUEST_URL_MAX (DISCORD_WEBHOOK_URL_MAX + 32)
#define DISCORD_NOTIFY_MAX_WORKERS 1
#define DISCORD_ALERT_QUEUE_MAX 8
#define DISCORD_ALERT_MAPSHOT_WAIT 0.75
#define DISCORD_ALERT_RESPONSE_MAX 4096
#define DISCORD_ALERT_RETRY_MAX_SECONDS 60.0
#define DISCORD_ALERT_FAILURE_WARNING_INTERVAL 30.0
#define DISCORD_ALERT_FOLLOWUP_WINDOW 300.0

typedef enum
{
	DISCORD_ALERT_MENTION,
	DISCORD_ALERT_KEYWORD,
	DISCORD_ALERT_DIRECT_MESSAGE,
	DISCORD_ALERT_JOIN,
	DISCORD_ALERT_TEST
} discord_alert_kind_t;

typedef struct
{
	discord_alert_kind_t kind;
	qboolean is_test;
	qboolean compact;
	qboolean map_changed;
	qboolean mode_changed;
	char sender[MAX_SCOREBOARDNAME];
	char title[MAX_SCOREBOARDNAME + 32]; /* of a join, whose message is the player count */
	char message[1024];
	char server[128];
	char map[MAX_QPATH];
	char mode[96];
	char gamedir[MAX_QPATH];
	char mapshot_url[301];
	char webhook_url[DISCORD_WEBHOOK_URL_MAX];
	char timestamp[32];
	double mapshot_deadline;
	unsigned int readmark; /* Host_MessageReadMark when it arrived */
	unsigned int join_id; /* for Host_JoinAlertIsCurrent */
} discord_alert_t;

typedef struct
{
	qboolean valid;
	char server[128];
	char map[MAX_QPATH];
	char mode[96];
	double last_alert_time;
} discord_followup_context_t;

typedef struct {
    char payload[DISCORD_PAYLOAD_MAX];
	char url[DISCORD_WEBHOOK_REQUEST_URL_MAX];
	qboolean is_test;
} discord_job_t;

typedef struct
{
	char body[DISCORD_ALERT_RESPONSE_MAX];
	size_t length;
	double retry_after;
} discord_http_response_t;

static discord_alert_t discord_alert_queue[DISCORD_ALERT_QUEUE_MAX];
static int discord_alert_queue_count;
static discord_followup_context_t discord_followup_context;
static discord_alert_t discord_alert_inflight;	// main thread's copy of what the worker is sending

static SDL_AtomicInt discord_test_status;
static SDL_AtomicInt discord_test_http_code;
static SDL_AtomicInt discord_community_status;
static SDL_AtomicInt discord_community_online_count;
static SDL_AtomicInt discord_community_completed_ticks;
static SDL_AtomicInt discord_workers_active;
static SDL_AtomicInt discord_notify_workers_active;
static SDL_AtomicInt discord_notify_failure_status;
static SDL_AtomicInt discord_notify_failure_http_code;
static SDL_AtomicInt discord_shutting_down;
static qboolean discord_initialized;
static discord_test_status_t discord_notify_last_warning_status;
static int discord_notify_last_warning_http_code;
static double discord_notify_next_warning;

static int DiscordNotifyThread(void *data);
static qboolean DiscordAlert_BuildPayload(const discord_alert_t *alert,
	char *out, size_t outsz);
static qboolean DiscordNotify_Enqueue(const char *raw_msg,
	const char *chat_body, discord_alert_kind_t kind, qboolean is_test);
static void DiscordAlert_ResetFollowup(void);

static void DiscordTest_SetResult(discord_test_status_t status, long http_code)
{
	SDL_SetAtomicInt(&discord_test_http_code, (int)http_code);
	SDL_SetAtomicInt(&discord_test_status, status);
}

static void DiscordNotify_SetFailure(discord_test_status_t status,
	long http_code)
{
	SDL_SetAtomicInt(&discord_notify_failure_http_code, (int)http_code);
	SDL_SetAtomicInt(&discord_notify_failure_status, status);
}

static size_t Discord_WriteResponse(void *contents, size_t size,
	size_t nmemb, void *userdata)
{
	discord_http_response_t *response = (discord_http_response_t *)userdata;
	size_t bytes, available, copied;

	if (size && nmemb > (size_t)-1 / size)
		return 0;
	bytes = size * nmemb;
	if (!response)
		return bytes;
	available = sizeof(response->body) - response->length - 1;
	copied = q_min(bytes, available);
	if (copied)
	{
		memcpy(response->body + response->length, contents, copied);
		response->length += copied;
		response->body[response->length] = 0;
	}
	/* A diagnostic response may be truncated, but must not abort the request. */
	return bytes;
}

static size_t Discord_ReadResponseHeader(char *contents, size_t size,
	size_t nmemb, void *userdata)
{
	static const char retry_after_header[] = "Retry-After:";
	discord_http_response_t *response = (discord_http_response_t *)userdata;
	char value[64];
	char *end;
	size_t bytes, offset, length;
	double seconds;

	if (size && nmemb > (size_t)-1 / size)
		return 0;
	bytes = size * nmemb;
	if (!response || bytes < sizeof(retry_after_header) - 1 ||
		q_strncasecmp(contents, retry_after_header,
			sizeof(retry_after_header) - 1))
		return bytes;

	offset = sizeof(retry_after_header) - 1;
	while (offset < bytes && (contents[offset] == ' ' || contents[offset] == '\t'))
		offset++;
	length = q_min(bytes - offset, sizeof(value) - 1);
	memcpy(value, contents + offset, length);
	value[length] = 0;
	seconds = strtod(value, &end);
	if (end != value && isfinite(seconds) && seconds >= 0.0)
		response->retry_after = seconds;
	return bytes;
}

static double Discord_ResponseRetryAfter(const discord_http_response_t *response)
{
	static const char key[] = "\"retry_after\"";
	const char *value;
	char *end;
	double seconds;

	if (response->retry_after >= 0.0)
		return response->retry_after;
	value = strstr(response->body, key);
	if (!value)
		return -1.0;
	value += sizeof(key) - 1;
	while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n')
		value++;
	if (*value++ != ':')
		return -1.0;
	while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n')
		value++;
	seconds = strtod(value, &end);
	if (end == value || !isfinite(seconds) || seconds < 0.0)
		return -1.0;
	return seconds;
}

static qboolean Discord_WaitForRetry(double seconds)
{
	Uint64 now, deadline, delay_ms;

	if (!isfinite(seconds) || seconds < 0.0 ||
		seconds > DISCORD_ALERT_RETRY_MAX_SECONDS)
		return false;
	delay_ms = (Uint64)ceil(seconds * 1000.0) + 1;
	now = SDL_GetTicks();
	deadline = now + delay_ms;
	while (now < deadline)
	{
		Uint64 remaining = deadline - now;

		if (SDL_GetAtomicInt(&discord_shutting_down))
			return false;
		SDL_Delay((Uint32)q_min(remaining, (Uint64)50));
		now = SDL_GetTicks();
	}
	return !SDL_GetAtomicInt(&discord_shutting_down);
}

static qboolean DiscordWorker_Begin(void)
{
	if (SDL_GetAtomicInt(&discord_shutting_down))
		return false;
	SDL_AddAtomicInt(&discord_workers_active, 1);
	if (SDL_GetAtomicInt(&discord_shutting_down))
	{
		SDL_AddAtomicInt(&discord_workers_active, -1);
		return false;
	}
	return true;
}

static void DiscordWorker_End(void)
{
	SDL_AddAtomicInt(&discord_workers_active, -1);
}

static qboolean DiscordNotifyWorker_Begin(void)
{
	int active;

	do
	{
		active = SDL_GetAtomicInt(&discord_notify_workers_active);
		if (active >= DISCORD_NOTIFY_MAX_WORKERS)
			return false;
	} while (!SDL_CompareAndSwapAtomicInt(&discord_notify_workers_active, active, active + 1));

	if (!DiscordWorker_Begin())
	{
		SDL_AddAtomicInt(&discord_notify_workers_active, -1);
		return false;
	}
	return true;
}

static void DiscordNotifyWorker_End(void)
{
	SDL_AddAtomicInt(&discord_notify_workers_active, -1);
	DiscordWorker_End();
}

static void DiscordWorkers_Shutdown(void)
{
	SDL_SetAtomicInt(&discord_shutting_down, 1);
	discord_alert_queue_count = 0;
	while (SDL_GetAtomicInt(&discord_workers_active) > 0)
		SDL_Delay(1);
}

/* Redact webhook token when printing URLs to logs/errors */
static void MaskDiscordURL(const char *url, char *out, size_t outsz)
{
    if (!url || !*url) { if (outsz) out[0] = 0; return; }
    const char *needle = "/api/webhooks/";
    const char *p = strstr(url, needle);
    if (!p) { q_strlcpy(out, "<invalid>", outsz); return; }
    size_t keep = (size_t)(p - url) + strlen(needle);
    if (keep >= outsz) keep = outsz ? outsz - 1 : 0;
    memcpy(out, url, keep);
    if (keep < outsz) q_strlcpy(out + keep, "REDACTED", outsz - keep);
}

// URL validation for Discord webhooks
static qboolean IsDiscordWebhookURL(const char *url)
{
    static const char *okprefixes[] = {
        "https://discord.com/api/webhooks/",
        "https://canary.discord.com/api/webhooks/",
        "https://ptb.discord.com/api/webhooks/",
        "https://discordapp.com/api/webhooks/", // legacy, optional
    };
    size_t i;

    if (!url || !*url || strlen(url) >= DISCORD_WEBHOOK_URL_MAX) return false;

    // reject control chars / whitespace
    for (const unsigned char *p = (const unsigned char*)url; *p; ++p)
        if (*p <= 0x20) return false;

    for (i = 0; i < sizeof(okprefixes)/sizeof(okprefixes[0]); ++i)
	{
		const char *p;

        if (Q_strncmp(url, okprefixes[i], strlen(okprefixes[i])))
			continue;

		/* Require a numeric webhook ID followed by a non-empty token. */
		p = url + strlen(okprefixes[i]);
		if (*p < '0' || *p > '9')
			return false;
		while (*p >= '0' && *p <= '9')
			p++;
		if (*p++ != '/' || !*p)
			return false;
		for (; *p; ++p)
			if (!((*p >= 'a' && *p <= 'z') ||
				(*p >= 'A' && *p <= 'Z') ||
				(*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ||
				*p == '.' || *p == '~'))
				return false;
		return true;
	}

    return false;
}

static char g_last_good_discord[256] = ""; // persists between calls

static void DiscordNotify_Callback(cvar_t* var)
{
	DiscordAlert_ResetFollowup();
	if (!var->string[0]) {            // empty is allowed
		g_last_good_discord[0] = 0;
		return;
	}

	if (IsDiscordWebhookURL(var->string)) {
		q_strlcpy(g_last_good_discord, var->string, sizeof(g_last_good_discord));
		return;
	}

	char masked[256];
	MaskDiscordURL(var->string, masked, sizeof(masked));
	Con_Printf("discord: invalid webhook URL ^m%s^m (expected .../api/webhooks/<id>/<token>)\n", masked);

	// Temporarily remove callback to prevent recursion, then restore it
	cvarcallback_t saved_callback = var->callback;
	var->callback = NULL;
	Cvar_SetQuick(var, g_last_good_discord); // guaranteed-valid (or empty)
	var->callback = saved_callback;
}

static int DiscordNotifyThread(void *data)
{
    discord_job_t *job = (discord_job_t*)data;
	discord_test_status_t test_status = DISCORD_TEST_TRANSPORT_ERROR;
	long http_code = 0;
	discord_http_response_t response;
	int attempt;

    CURL *curl = curl_easy_init();
    if (curl) {
        struct curl_slist *hdr = NULL;
        hdr = curl_slist_append(hdr, "Content-Type: application/json");

		if (hdr)
		{
			curl_easy_setopt(curl, CURLOPT_URL, job->url);
			curl_easy_setopt(curl, CURLOPT_POSTFIELDS, job->payload);
			curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(job->payload)); // exact body size
			curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr);
			curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Discord_WriteResponse);
			curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
			curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, Discord_ReadResponseHeader);
			curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response);
			curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 2000L);
			curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 1500L); // fail fast on connect
			curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
			curl_easy_setopt(curl, CURLOPT_USERAGENT, ENGINE_NAME_AND_VER);
			curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
			/* keep TLS verification ON (explicit) */
			curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
			curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#if CURL_AT_LEAST_VERSION(7, 85, 0)
			curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
#else
			curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
#endif

			for (attempt = 0; attempt < 2; ++attempt)
			{
				CURLcode rc;
				double retry_after;

				memset(&response, 0, sizeof(response));
				response.retry_after = -1.0;
				http_code = 0;
				rc = NET_CurlEasyPerform(curl);
				if (rc == CURLE_OPERATION_TIMEDOUT)
				{
					test_status = DISCORD_TEST_TIMEOUT;
					break;
				}
				if (rc != CURLE_OK)
				{
					test_status = DISCORD_TEST_TRANSPORT_ERROR;
					break;
				}

				curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
				if (http_code == 204 || http_code == 200)
				{
					test_status = DISCORD_TEST_DELIVERED;
					break;
				}
				if (http_code == 429 && attempt == 0)
				{
					retry_after = Discord_ResponseRetryAfter(&response);
					if (Discord_WaitForRetry(retry_after))
						continue;
				}
				test_status = DISCORD_TEST_HTTP_ERROR;
				break;
			}
		}

        curl_slist_free_all(hdr);
        curl_easy_cleanup(curl);
    }

	if (job->is_test)
		DiscordTest_SetResult(test_status, http_code);
	else if (test_status != DISCORD_TEST_DELIVERED)
		DiscordNotify_SetFailure(test_status, http_code);

	free(job);
	DiscordNotifyWorker_End();
    return 0;
}

typedef struct
{
	char *buffer;
	size_t capacity;
	size_t length;
	qboolean valid;
} discord_alert_json_writer_t;

typedef enum
{
	DISCORD_ALERT_SEND_STARTED,
	DISCORD_ALERT_SEND_RETRY,
	DISCORD_ALERT_SEND_DROPPED
} discord_alert_send_result_t;

static void DiscordAlert_CleanSpan(char *destination, size_t destination_size,
	const char *source, size_t source_length)
{
	size_t read, written = 0;
	qboolean pending_space = false;

	if (!destination_size)
		return;
	destination[0] = '\0';
	if (!source)
		return;

	for (read = 0; read < source_length && source[read]; ++read)
	{
		unsigned char c = dequake[(unsigned char)source[read]];

		if (c == '\r' || c == '\n' || c == '\t' || c == ' ')
		{
			pending_space = written > 0;
			continue;
		}
		if (c < 32 || c == 127)
			continue;
		if (pending_space)
		{
			if (written + 1 >= destination_size)
				break;
			destination[written++] = ' ';
			pending_space = false;
		}
		if (written + 1 >= destination_size)
			break;
		destination[written++] = (char)c;
	}
	destination[written] = '\0';
}

static void DiscordAlert_CleanText(char *destination, size_t destination_size,
	const char *source)
{
	if (!source)
	{
		if (destination_size)
			destination[0] = '\0';
		return;
	}
	while (*source == 1 || *source == 2)
		source++;
	DiscordAlert_CleanSpan(destination, destination_size, source, strlen(source));
}

static void DiscordAlert_EscapeMarkdown(char *destination,
	size_t destination_size, const char *source)
{
	static const char markdown[] = "\\`*_{}[]()#+-.!|>~";
	size_t written = 0;

	if (!destination_size)
		return;
	if (!source)
		source = "";
	while (*source && written + 1 < destination_size)
	{
		if (strchr(markdown, *source))
		{
			if (written + 2 >= destination_size)
				break;
			destination[written++] = '\\';
		}
		destination[written++] = *source++;
	}
	destination[written] = '\0';
}

static qboolean DiscordAlert_ParsePlayerChat(discord_alert_t *alert,
	const char *raw, const char *body)
{
	const char *sender_start;
	const char *sender_end;

	if (!raw || !body || body < raw + 2)
		return false;
	sender_start = raw + (raw[0] == 1 || raw[0] == 2);
	sender_end = body - 2; /* points at the ':' in the recognized ": " separator */
	if (sender_start < sender_end && sender_start[0] == '(' &&
		sender_end[-1] == ')')
	{
		sender_start++;
		sender_end--;
	}
	if (sender_end <= sender_start)
		return false;

	DiscordAlert_CleanSpan(alert->sender, sizeof(alert->sender), sender_start,
		(size_t)(sender_end - sender_start));
	DiscordAlert_CleanText(alert->message, sizeof(alert->message), body);
	return alert->sender[0] && alert->message[0];
}

static qboolean DiscordAlert_ParseDirectMessage(discord_alert_t *alert,
	const char *raw)
{
	const char *sender_start;
	const char *sender_end;
	const char *body;

	if (!raw || strncmp(raw, "dm [", 4))
		return false;
	sender_start = raw + 4;
	sender_end = strstr(sender_start, "]:");
	if (!sender_end)
		return false;
	body = sender_end + 2;
	while (*body == ' ')
		body++;

	DiscordAlert_CleanSpan(alert->sender, sizeof(alert->sender), sender_start,
		(size_t)(sender_end - sender_start));
	DiscordAlert_CleanText(alert->message, sizeof(alert->message), body);
	return alert->sender[0] && alert->message[0];
}

static void DiscordAlert_CaptureMode(discord_alert_t *alert)
{
	char mode[32] = "", gametype[32] = "", playmode[32] = "";
	char clean[64];
	const char *raw_mode;
	const char *mode_label;
	const char *playmode_label;

	Info_GetKey(cl.serverinfo, "mode", mode, sizeof(mode));
	Info_GetKey(cl.serverinfo, "gametype", gametype, sizeof(gametype));
	Info_GetKey(cl.serverinfo, "playmode", playmode, sizeof(playmode));
	raw_mode = mode[0] ? mode : gametype;
	mode_label = Discord_ModeLabel(raw_mode);
	playmode_label = Discord_PlaymodeLabel(playmode);

	if (mode_label)
		q_strlcpy(alert->mode, mode_label, sizeof(alert->mode));
	else if (raw_mode[0] && !q_isdigit((unsigned char)raw_mode[0]))
	{
		DiscordAlert_CleanText(clean, sizeof(clean), raw_mode);
		q_strlcpy(alert->mode, clean, sizeof(alert->mode));
	}
	else if (cl.gametype == GAME_COOP)
		q_strlcpy(alert->mode, "Co-op", sizeof(alert->mode));
	else if (cl.gametype == GAME_DEATHMATCH)
		q_strlcpy(alert->mode, "Deathmatch", sizeof(alert->mode));
	else
		q_strlcpy(alert->mode, "Multiplayer", sizeof(alert->mode));

	if (playmode_label && q_strcasecmp(alert->mode, playmode_label))
	{
		q_strlcat(alert->mode, " - ", sizeof(alert->mode));
		q_strlcat(alert->mode, playmode_label, sizeof(alert->mode));
	}
}

static void DiscordAlert_FormatTimestamp(char *destination,
	size_t destination_size, time_t timestamp)
{
	struct tm *utc;

	if (!destination_size)
		return;
	destination[0] = '\0';
	utc = gmtime(&timestamp); /* main thread only; copied before a worker starts */
	if (utc)
		strftime(destination, destination_size, "%Y-%m-%dT%H:%M:%SZ", utc);
}

static void DiscordAlert_CaptureContext(discord_alert_t *alert)
{
	char server_name[128] = "";
	char display_address[MAX_SERVER_ADDRESS_LEN] = "";

	DiscordAlert_FormatTimestamp(alert->timestamp, sizeof(alert->timestamp),
		time(NULL));
	if (cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback)
		return;

	DiscordAlert_CleanText(alert->map, sizeof(alert->map), cl.mapname);
	Info_GetKey(cl.serverinfo, "hostname", server_name, sizeof(server_name));
	DiscordAlert_CleanText(alert->server, sizeof(alert->server), server_name);
	if (!alert->server[0] || !q_strcasecmp(alert->server, "UNNAMED"))
	{
		NET_HostnameCache_FormatDisplay(lastmphost, net_hostport,
			display_address, sizeof(display_address));
		DiscordAlert_CleanText(alert->server, sizeof(alert->server),
			display_address);
	}
	DiscordAlert_CaptureMode(alert);
	if (alert->map[0])
		Mapshot_CurrentGameDir(alert->gamedir, sizeof(alert->gamedir));
}

/* Only messages follow up on each other, and only they can be unread. */
static qboolean DiscordAlert_IsMessage(const discord_alert_t *alert)
{
	return alert->kind != DISCORD_ALERT_TEST && alert->kind != DISCORD_ALERT_JOIN;
}

static void DiscordAlert_ResetFollowup(void)
{
	memset(&discord_followup_context, 0, sizeof(discord_followup_context));
}

static qboolean DiscordAlert_IsFollowup(const discord_alert_t *alert)
{
	if (!discord_followup_context.valid ||
		alert->kind == DISCORD_ALERT_TEST ||
		!alert->server[0] ||
		realtime < discord_followup_context.last_alert_time ||
		realtime - discord_followup_context.last_alert_time >
			DISCORD_ALERT_FOLLOWUP_WINDOW)
		return false;
	return !strcmp(alert->server, discord_followup_context.server);
}

static void DiscordAlert_RecordFollowupContext(const discord_alert_t *alert)
{
	discord_followup_context.valid = true;
	q_strlcpy(discord_followup_context.server, alert->server,
		sizeof(discord_followup_context.server));
	q_strlcpy(discord_followup_context.map, alert->map,
		sizeof(discord_followup_context.map));
	q_strlcpy(discord_followup_context.mode, alert->mode,
		sizeof(discord_followup_context.mode));
	discord_followup_context.last_alert_time = realtime;
}

static void DiscordAlert_PrepareFullCard(discord_alert_t *alert)
{
	alert->compact = false;
	alert->mapshot_url[0] = '\0';
	alert->mapshot_deadline = 0.0;
	if (alert->map[0])
	{
		if (!Mapshot_ResolveURL(alert->map, alert->gamedir,
			alert->mapshot_url, sizeof(alert->mapshot_url)))
			alert->mapshot_deadline = realtime + DISCORD_ALERT_MAPSHOT_WAIT;
	}
}

static void DiscordAlert_ParseMessage(discord_alert_t *alert,
	const char *raw, const char *chat_body, discord_alert_kind_t kind,
	qboolean is_test)
{
	qboolean parsed = false;

	memset(alert, 0, sizeof(*alert));
	alert->kind = kind;
	alert->is_test = is_test;
	alert->readmark = Host_MessageReadMark();
	if (kind == DISCORD_ALERT_MENTION || kind == DISCORD_ALERT_KEYWORD)
		parsed = DiscordAlert_ParsePlayerChat(alert, raw, chat_body);
	else if (kind == DISCORD_ALERT_DIRECT_MESSAGE)
		parsed = DiscordAlert_ParseDirectMessage(alert, raw);
	else
	{
		q_strlcpy(alert->sender, "QSS-M", sizeof(alert->sender));
		DiscordAlert_CleanText(alert->message, sizeof(alert->message), raw);
		parsed = alert->message[0] != '\0';
	}
	if (!parsed)
	{
		q_strlcpy(alert->sender, kind == DISCORD_ALERT_TEST ? "QSS-M" : "Player",
			sizeof(alert->sender));
		DiscordAlert_CleanText(alert->message, sizeof(alert->message), raw);
	}
	if (!alert->message[0])
		q_strlcpy(alert->message, "(empty message)", sizeof(alert->message));
}

static qboolean DiscordAlert_BuildSnapshot(discord_alert_t *alert,
	const char *raw, const char *chat_body, discord_alert_kind_t kind,
	qboolean is_test)
{
	DiscordAlert_ParseMessage(alert, raw, chat_body, kind, is_test);
	DiscordAlert_CaptureContext(alert);
	if (kind != DISCORD_ALERT_TEST)
	{
		alert->compact = DiscordAlert_IsFollowup(alert);
		if (alert->compact)
		{
			alert->map_changed = strcmp(alert->map, discord_followup_context.map) != 0;
			alert->mode_changed = strcmp(alert->mode, discord_followup_context.mode) != 0;
		}
		DiscordAlert_RecordFollowupContext(alert);
	}
	if (!alert->compact)
		DiscordAlert_PrepareFullCard(alert);
	return true;
}

static void DiscordAlertJSON_Init(discord_alert_json_writer_t *writer,
	char *buffer, size_t capacity)
{
	writer->buffer = buffer;
	writer->capacity = capacity;
	writer->length = 0;
	writer->valid = capacity > 0;
	if (capacity)
		buffer[0] = '\0';
}

static void DiscordAlertJSON_AppendBytes(discord_alert_json_writer_t *writer,
	const char *data, size_t length)
{
	if (!writer->valid || writer->length >= writer->capacity ||
		length > writer->capacity - writer->length - 1)
	{
		writer->valid = false;
		return;
	}
	memcpy(writer->buffer + writer->length, data, length);
	writer->length += length;
	writer->buffer[writer->length] = '\0';
}

static void DiscordAlertJSON_Append(discord_alert_json_writer_t *writer,
	const char *text)
{
	DiscordAlertJSON_AppendBytes(writer, text, strlen(text));
}

static void DiscordAlertJSON_AppendString(discord_alert_json_writer_t *writer,
	const char *text)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *p = (const unsigned char *)(text ? text : "");

	DiscordAlertJSON_Append(writer, "\"");
	while (writer->valid && *p)
	{
		char escaped[6];
		unsigned char c = *p++;

		if (c == '"' || c == '\\')
		{
			escaped[0] = '\\';
			escaped[1] = (char)c;
			DiscordAlertJSON_AppendBytes(writer, escaped, 2);
		}
		else if (c >= 32 && c < 127)
		{
			escaped[0] = (char)c;
			DiscordAlertJSON_AppendBytes(writer, escaped, 1);
		}
		else
		{
			escaped[0] = '\\';
			escaped[1] = 'u';
			escaped[2] = '0';
			escaped[3] = '0';
			escaped[4] = hex[(c >> 4) & 0xf];
			escaped[5] = hex[c & 0xf];
			DiscordAlertJSON_AppendBytes(writer, escaped, sizeof(escaped));
		}
	}
	DiscordAlertJSON_Append(writer, "\"");
}

static void DiscordAlertJSON_AppendField(discord_alert_json_writer_t *writer,
	const char *name, const char *value, qboolean inline_value,
	qboolean *have_field)
{
	if (!value || !value[0])
		return;
	if (*have_field)
		DiscordAlertJSON_Append(writer, ",");
	DiscordAlertJSON_Append(writer, "{\"name\":");
	DiscordAlertJSON_AppendString(writer, name);
	DiscordAlertJSON_Append(writer, ",\"value\":");
	DiscordAlertJSON_AppendString(writer, value);
	DiscordAlertJSON_Append(writer, inline_value ? ",\"inline\":true}" : "}");
	*have_field = true;
}

static qboolean DiscordAlert_BuildPayload(const discord_alert_t *alert,
	char *out, size_t outsz)
{
	discord_alert_json_writer_t writer;
	char author[MAX_SCOREBOARDNAME + 64];
	char message[2560], context_line[256];
	char server[256], map[2 * MAX_QPATH], mode[192];
	char color[16];
	qboolean have_field = false;
	int embed_color;

	if (!alert || !outsz)
		return false;
	DiscordAlert_EscapeMarkdown(message, sizeof(message), alert->message);
	DiscordAlert_EscapeMarkdown(server, sizeof(server), alert->server);
	DiscordAlert_EscapeMarkdown(map, sizeof(map), alert->map);
	DiscordAlert_EscapeMarkdown(mode, sizeof(mode), alert->mode);
	if (alert->kind == DISCORD_ALERT_JOIN)
	{
		q_strlcpy(author, alert->title, sizeof(author));
		embed_color = 5763719;
	}
	else if (alert->compact)
	{
		if (alert->kind == DISCORD_ALERT_DIRECT_MESSAGE)
			q_snprintf(author, sizeof(author), "%s - direct message", alert->sender);
		else
			q_strlcpy(author, alert->sender, sizeof(author));
		if (alert->map_changed)
		{
			q_snprintf(context_line, sizeof(context_line), "\n\n*Map changed to %s*",
				map[0] ? map : "unknown");
			q_strlcat(message, context_line, sizeof(message));
		}
		if (alert->mode_changed)
		{
			q_snprintf(context_line, sizeof(context_line), "%s*Mode changed to %s*",
				alert->map_changed ? "\n" : "\n\n", mode[0] ? mode : "unknown");
			q_strlcat(message, context_line, sizeof(message));
		}
		embed_color = alert->kind == DISCORD_ALERT_DIRECT_MESSAGE ?
			10181046 : 5793266;
	}
	else if (alert->kind == DISCORD_ALERT_DIRECT_MESSAGE)
	{
		q_snprintf(author, sizeof(author), "%s - direct message", alert->sender);
		embed_color = 10181046;
	}
	else if (alert->kind == DISCORD_ALERT_TEST)
	{
		q_strlcpy(author, "QSS-M - test alert", sizeof(author));
		embed_color = 15844367;
	}
	else
	{
		q_snprintf(author, sizeof(author), alert->kind == DISCORD_ALERT_KEYWORD ?
			"%s said" : "%s - mentioned you", alert->sender);
		embed_color = 5793266;
	}
	q_snprintf(color, sizeof(color), "%d", embed_color);

	DiscordAlertJSON_Init(&writer, out, outsz);
	DiscordAlertJSON_Append(&writer,
		"{\"username\":\"QSS-M Alerts\",\"allowed_mentions\":{\"parse\":[]},"
		"\"embeds\":[{\"author\":{\"name\":");
	DiscordAlertJSON_AppendString(&writer, author);
	DiscordAlertJSON_Append(&writer, "},\"description\":");
	DiscordAlertJSON_AppendString(&writer, message);
	DiscordAlertJSON_Append(&writer, ",\"color\":");
	DiscordAlertJSON_Append(&writer, color);
	if (!alert->compact && (server[0] || map[0] || mode[0]))
	{
		DiscordAlertJSON_Append(&writer, ",\"fields\":[");
		DiscordAlertJSON_AppendField(&writer, "Server", server, false, &have_field);
		DiscordAlertJSON_AppendField(&writer, "Map", map, true, &have_field);
		DiscordAlertJSON_AppendField(&writer, "Mode", mode, true, &have_field);
		DiscordAlertJSON_Append(&writer, "]");
	}
	if (!alert->compact && alert->mapshot_url[0] &&
		!q_strncasecmp(alert->mapshot_url, "https://", 8))
	{
		DiscordAlertJSON_Append(&writer, ",\"thumbnail\":{\"url\":");
		DiscordAlertJSON_AppendString(&writer, alert->mapshot_url);
		DiscordAlertJSON_Append(&writer, "}");
	}
	if (!alert->compact)
	{
		DiscordAlertJSON_Append(&writer,
			",\"footer\":{\"text\":\"QSS-M Alert\"}");
		if (alert->timestamp[0])
		{
			DiscordAlertJSON_Append(&writer, ",\"timestamp\":");
			DiscordAlertJSON_AppendString(&writer, alert->timestamp);
		}
	}
	DiscordAlertJSON_Append(&writer, "}]}");
	return writer.valid;
}

/* woods #playerbadge: a system notification in place of a Discord message */
static void DiscordAlert_NotifyHere(const discord_alert_t *alert)
{
	const char *what = "mentioned you";

	if (alert->kind == DISCORD_ALERT_JOIN)
		Host_NotifyJoin(alert->join_id);
	if (!DiscordAlert_IsMessage(alert))
		return;
	if (alert->kind == DISCORD_ALERT_KEYWORD)
		what = "said";
	else if (alert->kind == DISCORD_ALERT_DIRECT_MESSAGE)
		what = "messaged you";
	Host_NotifyMessage(alert->sender, what, alert->message, alert->readmark);
}

static discord_alert_send_result_t DiscordAlert_StartJob(
	const discord_alert_t *alert)
{
	discord_job_t *job;
	SDL_Thread *thread;
	int url_length;

	if (SDL_GetAtomicInt(&discord_shutting_down))
		return DISCORD_ALERT_SEND_DROPPED;
	if (SDL_GetAtomicInt(&discord_notify_workers_active) >= DISCORD_NOTIFY_MAX_WORKERS)
		return DISCORD_ALERT_SEND_RETRY;
	if (SDL_GetAtomicInt(&discord_notify_failure_status) != DISCORD_TEST_IDLE)
		return DISCORD_ALERT_SEND_RETRY; /* report it before losing track of what failed */

	job = (discord_job_t *)malloc(sizeof(*job));
	if (!job)
	{
		Con_DPrintf("discord: out of memory creating job\n");
		return DISCORD_ALERT_SEND_DROPPED;
	}
	if (!DiscordAlert_BuildPayload(alert, job->payload, sizeof(job->payload)))
	{
		Con_DWarning("Discord alert payload exceeded its fixed buffer\n");
		free(job);
		return DISCORD_ALERT_SEND_DROPPED;
	}
	url_length = q_snprintf(job->url, sizeof(job->url), "%s?wait=true",
		alert->webhook_url);
	if (url_length < 0 || (size_t)url_length >= sizeof(job->url))
	{
		free(job);
		return DISCORD_ALERT_SEND_DROPPED;
	}
	job->is_test = alert->is_test;

	if (!DiscordNotifyWorker_Begin())
	{
		free(job);
		return SDL_GetAtomicInt(&discord_shutting_down) ?
			DISCORD_ALERT_SEND_DROPPED : DISCORD_ALERT_SEND_RETRY;
	}
	thread = SDL_CreateThread(DiscordNotifyThread, "discord-notify", job);
	if (!thread)
	{
		Con_DPrintf("discord: failed to create thread: %s\n", SDL_GetError());
		free(job);
		DiscordNotifyWorker_End();
		return DISCORD_ALERT_SEND_DROPPED;
	}
	SDL_DetachThread(thread);
	discord_alert_inflight = *alert;
	return DISCORD_ALERT_SEND_STARTED;
}

static void DiscordAlert_RemoveFirst(void)
{
	if (discord_alert_queue_count <= 0)
		return;
	discord_alert_queue_count--;
	if (discord_alert_queue_count > 0)
		memmove(&discord_alert_queue[0], &discord_alert_queue[1],
			(size_t)discord_alert_queue_count * sizeof(discord_alert_queue[0]));
}

static void DiscordAlert_PromoteFirstCompact(void)
{
	int i;

	for (i = 0; i < discord_alert_queue_count; ++i)
	{
		if (!DiscordAlert_IsMessage(&discord_alert_queue[i]))
			continue;
		if (discord_alert_queue[i].compact)
			DiscordAlert_PrepareFullCard(&discord_alert_queue[i]);
		return;
	}
	DiscordAlert_ResetFollowup();
}

static qboolean DiscordAlert_Enqueue(const discord_alert_t *alert)
{
	if (discord_alert_queue_count >= DISCORD_ALERT_QUEUE_MAX)
	{
		qboolean dropped_context = DiscordAlert_IsMessage(&discord_alert_queue[0]) &&
			(!discord_alert_queue[0].compact || discord_alert_queue[0].map_changed ||
				discord_alert_queue[0].mode_changed);

		if (discord_alert_queue[0].is_test)
			DiscordTest_SetResult(DISCORD_TEST_TRANSPORT_ERROR, 0);
		DiscordAlert_NotifyHere(&discord_alert_queue[0]);
		DiscordAlert_RemoveFirst();
		if (dropped_context)
			DiscordAlert_PromoteFirstCompact();
		Con_DWarning("Discord alert queue full; dropped oldest alert\n");
	}
	discord_alert_queue[discord_alert_queue_count++] = *alert;
	return true;
}

/* A send failed, so whatever is waiting would most likely time out too, one
   after another. Show it all here instead, in a single notification. */
static void DiscordAlerts_FallBack(void)
{
	int i, kept = 0;

	DiscordAlert_NotifyHere(&discord_alert_inflight);
	for (i = 0; i < discord_alert_queue_count; ++i)
	{
		if (discord_alert_queue[i].is_test)
			discord_alert_queue[kept++] = discord_alert_queue[i];
		else
			DiscordAlert_NotifyHere(&discord_alert_queue[i]);
	}
	discord_alert_queue_count = kept;
	DiscordAlert_ResetFollowup();
}

static void DiscordNotify_ReportFailure(void)
{
	discord_test_status_t status =
		(discord_test_status_t)SDL_GetAtomicInt(&discord_notify_failure_status);
	int http_code;

	if (status == DISCORD_TEST_IDLE ||
		!SDL_CompareAndSwapAtomicInt(&discord_notify_failure_status, status,
			DISCORD_TEST_IDLE))
		return;
	DiscordAlerts_FallBack();
	http_code = SDL_GetAtomicInt(&discord_notify_failure_http_code);
	if (status == discord_notify_last_warning_status &&
		http_code == discord_notify_last_warning_http_code &&
		realtime < discord_notify_next_warning)
		return;

	discord_notify_last_warning_status = status;
	discord_notify_last_warning_http_code = http_code;
	discord_notify_next_warning = realtime +
		DISCORD_ALERT_FAILURE_WARNING_INTERVAL;
	if (status == DISCORD_TEST_TIMEOUT)
		Con_Warning("Discord alert timed out; delivery could not be confirmed\n");
	else if (status == DISCORD_TEST_HTTP_ERROR)
		Con_Warning("Discord alert rejected with HTTP %d\n", http_code);
	else
		Con_Warning("Discord alert delivery could not be confirmed\n");
}

static void DiscordAlerts_Frame(void)
{
	if (discord_followup_context.valid && VID_HasMouseOrInputFocus())
		DiscordAlert_ResetFollowup();
	DiscordNotify_ReportFailure();
	while (discord_alert_queue_count > 0)
	{
		discord_alert_t *alert = &discord_alert_queue[0];
		discord_alert_send_result_t result;
		qboolean dropped_context;

		if (alert->kind == DISCORD_ALERT_JOIN && !Host_JoinAlertIsCurrent(alert->join_id))
		{
			DiscordAlert_RemoveFirst();
			continue;
		}
		if (!alert->mapshot_url[0] && alert->map[0] &&
			realtime < alert->mapshot_deadline)
		{
			if (!Mapshot_ResolveURL(alert->map, alert->gamedir,
				alert->mapshot_url, sizeof(alert->mapshot_url)))
				break;
		}

		result = DiscordAlert_StartJob(alert);
		if (result == DISCORD_ALERT_SEND_RETRY)
			break;
		dropped_context = result == DISCORD_ALERT_SEND_DROPPED &&
			DiscordAlert_IsMessage(alert) && (!alert->compact || alert->map_changed || alert->mode_changed);
		if (result == DISCORD_ALERT_SEND_DROPPED && alert->is_test)
			DiscordTest_SetResult(DISCORD_TEST_TRANSPORT_ERROR, 0);
		else if (result == DISCORD_ALERT_SEND_DROPPED)
			DiscordAlert_NotifyHere(alert);
		DiscordAlert_RemoveFirst();
		if (dropped_context)
			DiscordAlert_PromoteFirstCompact();
	}
}

static qboolean DiscordNotify_Enqueue(const char *raw_msg,
	const char *chat_body, discord_alert_kind_t kind, qboolean is_test)
{
	discord_alert_t alert;

	if (!con_notifydiscord.string[0])
		return false;
	if (!IsDiscordWebhookURL(con_notifydiscord.string))
	{
		char masked[256];
		MaskDiscordURL(con_notifydiscord.string, masked, sizeof(masked));
		Con_Printf("discord: invalid webhook URL ^m%s^m (expected .../api/webhooks/<id>/<token>)\n", masked);
		return false;
	}

	DiscordAlert_BuildSnapshot(&alert, raw_msg, chat_body, kind, is_test);
	q_strlcpy(alert.webhook_url, con_notifydiscord.string,
		sizeof(alert.webhook_url));
	return DiscordAlert_Enqueue(&alert);
}

/* One message, one alert: Discord if there is a webhook for it, or else a
   system notification. Discord's own app may well show one for the former. The
   badge counts unread messages, however and whenever they are delivered. */
static void DiscordNotify_Message(const char *raw_message,
	const char *chat_body, discord_alert_kind_t kind)
{
	discord_alert_t alert;

	Sys_IncrementDockNotificationBadge();
	if (DiscordNotify_Enqueue(raw_message, chat_body, kind, false))
	{
		SDL_FlashWindow((SDL_Window *)VID_GetWindow(), SDL_FLASH_BRIEFLY);
		return;
	}
	DiscordAlert_ParseMessage(&alert, raw_message, chat_body, kind, false);
	DiscordAlert_NotifyHere(&alert); /* flashes the window itself if it has to */
}

void Discord_NotifyMention(const char *raw_message, const char *chat_body,
	qboolean keyword)
{
	DiscordNotify_Message(raw_message, chat_body,
		keyword ? DISCORD_ALERT_KEYWORD : DISCORD_ALERT_MENTION);
}

void Discord_NotifyDirectMessage(const char *raw_message)
{
	DiscordNotify_Message(raw_message, NULL, DISCORD_ALERT_DIRECT_MESSAGE);
}

qboolean Discord_WantsJoins(void)
{
	return con_notifydiscord_joins.value > 0 && con_notifydiscord.string[0] &&
		IsDiscordWebhookURL(con_notifydiscord.string);
}

/* Always a full card, which messages don't count as one of theirs. It leaves
   the window and the badge alone, as nothing is waiting to be read. */
qboolean Discord_NotifyJoin(const char *title, const char *players,
	unsigned int id)
{
	discord_alert_t alert;

	if (!Discord_WantsJoins())
		return false;
	memset(&alert, 0, sizeof(alert));
	alert.kind = DISCORD_ALERT_JOIN;
	alert.join_id = id;
	q_strlcpy(alert.title, title, sizeof(alert.title));
	q_strlcpy(alert.message, players, sizeof(alert.message));
	q_strlcpy(alert.webhook_url, con_notifydiscord.string,
		sizeof(alert.webhook_url));
	DiscordAlert_CaptureContext(&alert);
	DiscordAlert_PrepareFullCard(&alert);
	return DiscordAlert_Enqueue(&alert);
}

discord_test_status_t Discord_NotifyTest(void)
{
	if (SDL_GetAtomicInt(&discord_test_status) == DISCORD_TEST_SENDING)
		return DISCORD_TEST_SENDING;

	if (!con_notifydiscord.string[0] || !IsDiscordWebhookURL(con_notifydiscord.string))
		return DISCORD_TEST_NOT_CONFIGURED;

	DiscordTest_SetResult(DISCORD_TEST_SENDING, 0);
	if (!DiscordNotify_Enqueue("Menu Discord alert test", NULL,
		DISCORD_ALERT_TEST, true))
	{
		DiscordTest_SetResult(DISCORD_TEST_TRANSPORT_ERROR, 0);
		return DISCORD_TEST_TRANSPORT_ERROR;
	}
	return DISCORD_TEST_SENDING;
}

discord_test_status_t Discord_NotifyTestStatus(int *http_code)
{
	discord_test_status_t status =
		(discord_test_status_t)SDL_GetAtomicInt(&discord_test_status);

	if (http_code)
		*http_code = SDL_GetAtomicInt(&discord_test_http_code);
	return status;
}

/*
==============================================================================

	DISCORD COMMUNITY API

==============================================================================
*/

// woods #discord
#define DISCORD_COMMUNITY_RESPONSE_MAX (64 * 1024)
#define DISCORD_COMMUNITY_READY_CACHE_MS 60000u
#define DISCORD_COMMUNITY_ERROR_CACHE_MS 15000u

typedef struct
{
	char *data;
	size_t size;
} discord_community_response_t;

static size_t DiscordCommunity_WriteResponse(void *contents, size_t size,
	size_t nmemb, void *userdata)
{
	discord_community_response_t *response =
		(discord_community_response_t *)userdata;
	size_t bytes;
	char *resized;

	if (!response || (size && nmemb > (size_t)-1 / size))
		return 0;
	bytes = size * nmemb;
	if (response->size > DISCORD_COMMUNITY_RESPONSE_MAX ||
		bytes > DISCORD_COMMUNITY_RESPONSE_MAX - response->size)
		return 0;

	resized = (char *)realloc(response->data, response->size + bytes + 1);
	if (!resized)
		return 0;
	response->data = resized;
	memcpy(response->data + response->size, contents, bytes);
	response->size += bytes;
	response->data[response->size] = 0;
	return bytes;
}

static void DiscordCommunity_SetCurlOptions(CURL *curl)
{
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 5000L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "QSS-M");
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#if CURL_AT_LEAST_VERSION(7, 85, 0)
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif
}

static qboolean DiscordCommunity_CopyInviteCode(const char *url,
	char *code, size_t codesize)
{
	static const char *prefixes[] = {
		"https://discord.gg/",
		"https://discord.com/invite/",
		"https://discordapp.com/invite/"
	};
	size_t i;

	if (!url || !code || codesize < 2)
		return false;
	for (i = 0; i < Q_COUNTOF(prefixes); ++i)
	{
		const char *start;
		const char *end;
		size_t len;

		if (Q_strncmp(url, prefixes[i], strlen(prefixes[i])))
			continue;
		start = url + strlen(prefixes[i]);
		end = start;
		while ((*end >= 'a' && *end <= 'z') ||
			(*end >= 'A' && *end <= 'Z') ||
			(*end >= '0' && *end <= '9') || *end == '-' || *end == '_')
			end++;
		len = (size_t)(end - start);
		if (!len || len >= codesize || (*end && *end != '?' && *end != '#'))
			return false;
		memcpy(code, start, len);
		code[len] = 0;
		return true;
	}
	return false;
}

static qboolean DiscordCommunity_FetchInviteCode(char *code, size_t codesize)
{
	CURL *curl = curl_easy_init();
	CURLcode result;
	const char *redirect_url = NULL;
	long http_code = 0;
	qboolean valid = false;

	if (!curl)
		return false;
	curl_easy_setopt(curl, CURLOPT_URL, DISCORD_COMMUNITY_URL);
	curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	DiscordCommunity_SetCurlOptions(curl);

	result = NET_CurlEasyPerform(curl);
	if (result == CURLE_OK)
	{
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
		curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &redirect_url);
		if (http_code >= 300 && http_code < 400)
			valid = DiscordCommunity_CopyInviteCode(redirect_url, code, codesize);
	}
	curl_easy_cleanup(curl);
	return valid;
}

static qboolean DiscordCommunity_FetchOnlineCount(const char *invite_code,
	int *online_count)
{
	discord_community_response_t response = {NULL, 0};
	char url[256];
	CURL *curl;
	CURLcode result;
	long http_code = 0;
	json_t *json = NULL;
	const double *presence;
	qboolean valid = false;

	q_snprintf(url, sizeof(url),
		"https://discord.com/api/v10/invites/%s?with_counts=true", invite_code);
	curl = curl_easy_init();
	if (!curl)
		return false;
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, DiscordCommunity_WriteResponse);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	DiscordCommunity_SetCurlOptions(curl);

	result = NET_CurlEasyPerform(curl);
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
	if (result == CURLE_OK && http_code == 200 && response.data)
	{
		json = JSON_Parse(response.data);
		if (json && json->root && json->root->type == JSON_OBJECT)
		{
			presence = JSON_FindNumber(json->root, "approximate_presence_count");
			if (presence && isfinite(*presence) && *presence >= 0.0 &&
				*presence <= INT_MAX)
			{
				*online_count = (int)*presence;
				valid = true;
			}
		}
	}
	if (json)
		JSON_Free(json);
	free(response.data);
	curl_easy_cleanup(curl);
	return valid;
}

static void DiscordCommunity_SetResult(discord_community_status_t status,
	int online_count)
{
	SDL_SetAtomicInt(&discord_community_online_count, online_count);
	/* SDL atomics are int-sized, so this stores the low 32 bits of the tick
	   count. Discord_CommunityRefresh compares with unsigned 32-bit
	   subtraction, which stays correct when the counter wraps. */
	SDL_SetAtomicInt(&discord_community_completed_ticks, (int)(Uint32)SDL_GetTicks());
	SDL_SetAtomicInt(&discord_community_status, status);
}

static int DiscordCommunityThread(void *unused)
{
	char invite_code[128];
	int online_count;

	(void)unused;
	if (DiscordCommunity_FetchInviteCode(invite_code, sizeof(invite_code)) &&
		DiscordCommunity_FetchOnlineCount(invite_code, &online_count))
		DiscordCommunity_SetResult(DISCORD_COMMUNITY_READY, online_count);
	else
		DiscordCommunity_SetResult(DISCORD_COMMUNITY_ERROR, 0);
	DiscordWorker_End();
	return 0;
}

void Discord_CommunityRefresh(void)
{
	discord_community_status_t status =
		(discord_community_status_t)SDL_GetAtomicInt(&discord_community_status);
	Uint32 now = (Uint32)SDL_GetTicks();
	Uint32 completed = (Uint32)SDL_GetAtomicInt(&discord_community_completed_ticks);
	Uint32 cache_ms = status == DISCORD_COMMUNITY_READY ?
		DISCORD_COMMUNITY_READY_CACHE_MS : DISCORD_COMMUNITY_ERROR_CACHE_MS;
	SDL_Thread *thread;

	if (SDL_GetAtomicInt(&discord_shutting_down))
		return;
	if (status == DISCORD_COMMUNITY_LOADING)
		return;
	if ((status == DISCORD_COMMUNITY_READY ||
		status == DISCORD_COMMUNITY_ERROR) && now - completed < cache_ms)
		return;

	if (!DiscordWorker_Begin())
		return;
	SDL_SetAtomicInt(&discord_community_status, DISCORD_COMMUNITY_LOADING);
	thread = SDL_CreateThread(DiscordCommunityThread, "discord-community", NULL);
	if (thread)
		SDL_DetachThread(thread);
	else
	{
		DiscordWorker_End();
		DiscordCommunity_SetResult(DISCORD_COMMUNITY_ERROR, 0);
	}
}

discord_community_status_t Discord_CommunityStatus(int *online_count)
{
	discord_community_status_t status =
		(discord_community_status_t)SDL_GetAtomicInt(&discord_community_status);

	if (online_count)
		*online_count = SDL_GetAtomicInt(&discord_community_online_count);
	return status;
}

/*
==============================================================================

	PUBLIC LIFECYCLE

==============================================================================
*/

void Discord_Init(void)
{
	if (discord_initialized)
		return;

	SDL_SetAtomicInt(&discord_shutting_down, 0);
	SDL_SetAtomicInt(&discord_workers_active, 0);
	SDL_SetAtomicInt(&discord_notify_workers_active, 0);
	SDL_SetAtomicInt(&discord_test_status, DISCORD_TEST_IDLE);
	SDL_SetAtomicInt(&discord_test_http_code, 0);
	SDL_SetAtomicInt(&discord_community_status, DISCORD_COMMUNITY_IDLE);
	SDL_SetAtomicInt(&discord_community_online_count, 0);
	SDL_SetAtomicInt(&discord_community_completed_ticks, 0);
	SDL_SetAtomicInt(&discord_notify_failure_status, DISCORD_TEST_IDLE);
	SDL_SetAtomicInt(&discord_notify_failure_http_code, 0);
	discord_alert_queue_count = 0;
	discord_notify_last_warning_status = DISCORD_TEST_IDLE;
	discord_notify_last_warning_http_code = 0;
	discord_notify_next_warning = 0.0;
	DiscordAlert_ResetFollowup();

	Cvar_RegisterVariable(&cl_discord_presence);
	Cvar_SetCompletion(&cl_discord_presence, &DiscordPresence_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable(&con_notifydiscord);
	Cvar_SetCallback(&con_notifydiscord, &DiscordNotify_Callback);
	Cvar_RegisterVariable(&con_notifydiscord_joins);

	DiscordPresence_Init();
	discord_initialized = true;
}

void Discord_Shutdown(void)
{
	if (!discord_initialized)
		return;

	DiscordPresence_Shutdown();
	DiscordWorkers_Shutdown();
	discord_initialized = false;
}

void Discord_Frame(void)
{
	if (!discord_initialized)
		return;

	DiscordAlerts_Frame();
	DiscordPresence_Frame();
}
