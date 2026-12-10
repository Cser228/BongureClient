// Bongure Client {
#include <base/dbg.h>
#include <base/hash.h>
#include <base/mem.h>
#include <base/net.h>
#include <base/secure.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/discord.h>
#include <engine/shared/config.h>
#include <engine/shared/json.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#if defined(CONF_FAMILY_WINDOWS)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#endif

#if !defined(CONF_FAMILY_WINDOWS) || !defined(EWOULDBLOCK)
static bool WouldBlock()
{
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
	return errno == EAGAIN || errno == EWOULDBLOCK;
#else
	return errno == EAGAIN;
#endif
}
#endif

static constexpr int RPC_VERSION = 1;
static constexpr const char *APPLICATION_ID = "1488949018091323485";
static constexpr const char *LARGE_IMAGE_KEY = "bongure_logo";

static constexpr int MAX_IPC_MESSAGE = 4096;
static constexpr int MAX_IPC_BUFFER = 65536;
static constexpr int RECONNECT_SECONDS = 10;
static constexpr int ACTIVITY_UPDATE_SECONDS = 5;

enum EOpcode
{
	OP_HANDSHAKE = 0,
	OP_FRAME = 1,
	OP_CLOSE = 2,
	OP_PING = 3,
	OP_PONG = 4,
};

static void Ip(uint8_t *pOut, uint32_t Value)
{
	pOut[0] = (uint8_t)(Value & 0xff);
	pOut[1] = (uint8_t)((Value >> 8) & 0xff);
	pOut[2] = (uint8_t)((Value >> 16) & 0xff);
	pOut[3] = (uint8_t)((Value >> 24) & 0xff);
}

static uint32_t IpGet(const uint8_t *pIn)
{
	return (uint32_t)pIn[0] | ((uint32_t)pIn[1] << 8) | ((uint32_t)pIn[2] << 16) | ((uint32_t)pIn[3] << 24);
}

static const char *ApplicationId() {
	return APPLICATION_ID;
}

static const char *LargeImageKey() {
	return LARGE_IMAGE_KEY;
}

class CDiscord : public IDiscord
{
	struct SActivity
	{
		bool m_Instance = false;
		char m_aDetails[128] = "";
		char m_aState[128] = "";
		char m_aLargeImage[64] = "";
		char m_aLargeText[128] = "";
		int64_t m_StartTimestamp = 0;
		char m_aPartyId[80] = "";
		int m_PartyCurrent = 0;
		int m_PartyMax = 0;
		char m_aJoinSecret[256] = "";
	};

#if defined(CONF_FAMILY_WINDOWS)
	HANDLE m_Pipe = INVALID_HANDLE_VALUE;
#else
	int m_Socket = -1;
#endif
	bool m_Connected = false;
	bool m_Enabled = false;
	bool m_Handshaked = false;
	bool m_UpdateActivity = true;
	int64_t m_LastActivityUpdate = 0;
	int64_t m_LastConnectAttempt = 0;

	std::string m_ReceiveBuffer;
	SActivity m_Activity;

	static std::thread::id &MainThreadId()
	{
		static std::thread::id s_Id = std::this_thread::get_id();
		return s_Id;
	}

	bool OnMainThread() const { return std::this_thread::get_id() == MainThreadId(); }

#if defined(CONF_FAMILY_WINDOWS)
	bool OpenPipe(int Index)
	{
		char aPath[64];
		str_format(aPath, sizeof(aPath), "\\\\?\\pipe\\discord-ipc-%d", Index);
		HANDLE h = CreateFileA(aPath, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if(h == INVALID_HANDLE_VALUE)
			return false;
		m_Pipe = h;
		return true;
	}

	void CloseSocket()
	{
		if(m_Pipe != INVALID_HANDLE_VALUE)
		{
			CloseHandle(m_Pipe);
			m_Pipe = INVALID_HANDLE_VALUE;
		}
	}

	bool WriteAll(const void *pData, size_t Size)
	{
		if(m_Pipe == INVALID_HANDLE_VALUE)
			return false;
		DWORD Written = 0;
		return WriteFile(m_Pipe, pData, (DWORD)Size, &Written, nullptr) && Written == Size;
	}

	int ReadAvailable(std::string &Out)
	{
		if(m_Pipe == INVALID_HANDLE_VALUE)
			return -1;
		DWORD Available = 0;
		if(!PeekNamedPipe(m_Pipe, nullptr, 0, nullptr, &Available, nullptr))
			return -1;
		if(Available == 0)
			return 0;
		char aBuf[2048];
		DWORD Read = 0;
		if(!ReadFile(m_Pipe, aBuf, std::min<DWORD>(Available, sizeof(aBuf)), &Read, nullptr))
			return -1;
		Out.append(aBuf, Read);
		return (int)Read;
	}
#else
	bool OpenPipe(int Index)
	{
		char aPath[256];
		const char *pDir = getenv("XDG_RUNTIME_DIR");
		if(!pDir || !pDir[0])
			pDir = getenv("TMPDIR");
		if(!pDir || !pDir[0])
			pDir = getenv("TMP");
		if(!pDir || !pDir[0])
			pDir = getenv("TEMP");
		if(!pDir || !pDir[0])
			pDir = "/tmp";
		str_format(aPath, sizeof(aPath), "%s/discord-ipc-%d", pDir, Index);

		struct sockaddr_un Addr;
		mem_zero(&Addr, sizeof(Addr));
		Addr.sun_family = AF_UNIX;
		str_copy(Addr.sun_path, aPath, sizeof(Addr.sun_path));

		int Sock = socket(AF_UNIX, SOCK_STREAM, 0);
		if(Sock < 0)
			return false;
		if(connect(Sock, reinterpret_cast<struct sockaddr *>(&Addr), sizeof(Addr)) != 0)
		{
			close(Sock);
			return false;
		}
		const int Flags = fcntl(Sock, F_GETFL, 0);
		fcntl(Sock, F_SETFL, Flags | O_NONBLOCK);
		m_Socket = Sock;
		return true;
	}

	void CloseSocket()
	{
		if(m_Socket >= 0)
		{
			close(m_Socket);
			m_Socket = -1;
		}
	}

	bool WriteAll(const void *pData, size_t Size)
	{
		if(m_Socket < 0)
			return false;
		const char *p = static_cast<const char *>(pData);
		size_t Sent = 0;
		while(Sent < Size)
		{
			const ssize_t n = write(m_Socket, p + Sent, Size - Sent);
			if(n > 0)
			{
				Sent += (size_t)n;
				continue;
			}
			if(n < 0 && WouldBlock())
			{
				usleep(1000);
				continue;
			}
			return false;
		}
		return true;
	}

	int ReadAvailable(std::string &Out)
	{
		if(m_Socket < 0)
			return -1;
		char aBuf[2048];
		int Total = 0;
		while(true)
		{
			const ssize_t n = read(m_Socket, aBuf, sizeof(aBuf));
			if(n > 0)
			{
				Out.append(aBuf, (size_t)n);
				Total += (int)n;
				continue;
			}
			if(n == 0)
				return -1;
			if(WouldBlock())
				return Total;
			return -1;
		}
	}
#endif

	void Disconnect()
	{
		if(m_Connected)
			SendFrame(OP_CLOSE, "{}");
		CloseSocket();
		m_Connected = false;
		m_Handshaked = false;
		m_ReceiveBuffer.clear();
	}

	bool SendFrame(int Opcode, const char *pPayload)
	{
		if(!m_Connected)
			return false;
		const uint32_t Length = (uint32_t)str_length(pPayload);
		uint8_t aHeader[8];
		Ip(&aHeader[0], (uint32_t)Opcode);
		Ip(&aHeader[4], Length);
		if(!WriteAll(aHeader, sizeof(aHeader)))
			return false;
		if(Length > 0 && !WriteAll(pPayload, Length))
			return false;
		return true;
	}

	void TryConnect()
	{
		const char *pAppId = ApplicationId();
		if(!pAppId || pAppId[0] == '\0')
		{
			dbg_msg("discord", "no application id configured, set tc_discord_application_id");
			return;
		}

		for(int i = 0; i < 10; i++)
		{
			if(!OpenPipe(i))
				continue;
			m_Connected = true;
			m_Handshaked = false;
			m_ReceiveBuffer.clear();

			char aHandshake[256];
			str_format(aHandshake, sizeof(aHandshake), "{\"v\":%d,\"client_id\":\"%s\"}", RPC_VERSION, pAppId);
			if(!SendFrame(OP_HANDSHAKE, aHandshake))
			{
				Disconnect();
				continue;
			}
			m_Handshaked = true;
			m_UpdateActivity = true;
			dbg_msg("discord", "connected to discord ipc (pipe %d)", i);
			return;
		}
	}

	void HandleFrame(int Opcode, const std::string &Payload)
	{
		if(Opcode == OP_PING)
		{
			SendFrame(OP_PONG, Payload.c_str());
			return;
		}
		if(Opcode == OP_CLOSE)
		{
			dbg_msg("discord", "discord closed the connection");
			Disconnect();
			return;
		}
		if(Opcode != OP_FRAME)
			return;

		json_value *pJson = JsonParse(Payload.c_str(), Payload.size());
		if(!pJson)
			return;

		const json_value *pCommand = json_object_get(pJson, "cmd");
		const json_value *pEvent = json_object_get(pJson, "evt");
		const char *pCmd = pCommand && pCommand->type == json_string ? pCommand->u.string.ptr : "";
		const char *pEvt = pEvent && pEvent->type == json_string ? pEvent->u.string.ptr : "";

		if(str_comp(pCmd, "DISPATCH") == 0)
		{
			if(str_comp(pEvt, "READY") == 0)
				dbg_msg("discord", "rich presence ready");
			else if(str_comp(pEvt, "ACTIVITY_JOIN") == 0)
			{
				const json_value *pData = json_object_get(pJson, "data");
				const json_value *pSecret = pData ? json_object_get(pData, "secret") : nullptr;
				if(pSecret && pSecret->type == json_string)
				{
					IClient *pClient = Kernel()->RequestInterface<IClient>();
					if(pClient)
						pClient->Connect(pSecret->u.string.ptr);
				}
			}
			else if(str_comp(pEvt, "ERROR") == 0)
			{
				const json_value *pData = json_object_get(pJson, "data");
				const json_value *pMsg = pData ? json_object_get(pData, "message") : nullptr;
				dbg_msg("discord", "discord error: %s", pMsg && pMsg->type == json_string ? pMsg->u.string.ptr : "unknown");
			}
		}
		else if(str_comp(pCmd, "SET_ACTIVITY") == 0)
		{
			const json_value *pEvtField = json_object_get(pJson, "evt");
			if(pEvtField && pEvtField->type == json_string && str_comp(pEvtField->u.string.ptr, "ERROR") == 0)
			{
				const json_value *pData = json_object_get(pJson, "data");
				const json_value *pMsg = pData ? json_object_get(pData, "message") : nullptr;
				dbg_msg("discord", "activity rejected: %s", pMsg && pMsg->type == json_string ? pMsg->u.string.ptr : "unknown");
			}
		}

		json_value_free(pJson);
	}

	void Pump()
	{
		if(!m_Connected)
			return;

		if(ReadAvailable(m_ReceiveBuffer) < 0)
		{
			dbg_msg("discord", "discord connection lost");
			Disconnect();
			return;
		}

		if(m_ReceiveBuffer.size() > MAX_IPC_BUFFER)
		{
			dbg_msg("discord", "ipc buffer overflow, dropping connection");
			Disconnect();
			return;
		}

		while(m_ReceiveBuffer.size() >= 8)
		{
			const uint32_t Opcode = IpGet(reinterpret_cast<const uint8_t *>(m_ReceiveBuffer.data()));
			const uint32_t Length = IpGet(reinterpret_cast<const uint8_t *>(m_ReceiveBuffer.data() + 4));
			if(Length > (uint32_t)MAX_IPC_MESSAGE)
			{
				dbg_msg("discord", "ipc frame too large (%u), dropping connection", Length);
				Disconnect();
				return;
			}
			if(m_ReceiveBuffer.size() < 8 + Length)
				break;
			std::string Payload = m_ReceiveBuffer.substr(8, Length);
			m_ReceiveBuffer.erase(0, 8 + Length);
			HandleFrame((int)Opcode, Payload);
			if(!m_Connected)
				return;
		}
	}

	void BuildActivity(char *pOut, int OutSize) const
	{
		char aDetails[512];
		char aState[512];
		char aLargeText[512];
		char aPartyId[256];
		char aJoin[768];
		EscapeJson(aDetails, sizeof(aDetails), m_Activity.m_aDetails);
		EscapeJson(aState, sizeof(aState), m_Activity.m_aState);
		EscapeJson(aLargeText, sizeof(aLargeText), m_Activity.m_aLargeText);
		EscapeJson(aPartyId, sizeof(aPartyId), m_Activity.m_aPartyId);
		EscapeJson(aJoin, sizeof(aJoin), m_Activity.m_aJoinSecret);

		int Len = snprintf(pOut, OutSize,
			"{\"details\":\"%s\",\"state\":\"%s\","
			"\"timestamps\":{\"start\":%lld},"
			"\"assets\":{\"large_image\":\"%s\",\"large_text\":\"%s\"}",
			aDetails, aState, (long long)m_Activity.m_StartTimestamp,
			m_Activity.m_aLargeImage[0] ? m_Activity.m_aLargeImage : LargeImageKey(), aLargeText);
		if(Len < 0 || Len >= OutSize)
			return;

		if(m_Activity.m_Instance)
		{
			const int Written = snprintf(pOut + Len, OutSize - Len,
				",\"party\":{\"id\":\"%s\",\"size\":[%d,%d]},\"secrets\":{\"join\":\"%s\"},\"instance\":true",
				aPartyId, m_Activity.m_PartyCurrent, m_Activity.m_PartyMax, aJoin);
			Len += Written < 0 ? 0 : Written;
		}
		if(Len < 0 || Len >= OutSize)
			return;
		snprintf(pOut + Len, OutSize - Len, "}");
	}

	static int ProcessId()
	{
#if defined(CONF_FAMILY_WINDOWS)
		return (int)GetCurrentProcessId();
#else
		return (int)getpid();
#endif
	}

	void SendActivity()
	{
		if(!m_Connected || !m_Handshaked)
			return;

		char aActivity[2048];
		BuildActivity(aActivity, sizeof(aActivity));

		uint64_t aNonceBytes[2];
		secure_random_fill(aNonceBytes, sizeof(aNonceBytes));
		char aNonce[40];
		str_format(aNonce, sizeof(aNonce), "%016llx%016llx", (unsigned long long)aNonceBytes[0],
			(unsigned long long)aNonceBytes[1]);

		char aPayload[2400];
		str_format(aPayload, sizeof(aPayload),
			"{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%d,\"activity\":%s},\"nonce\":\"%s\"}",
			ProcessId(), aActivity, aNonce);
		if(!SendFrame(OP_FRAME, aPayload))
		{
			dbg_msg("discord", "failed to send activity, dropping connection");
			Disconnect();
		}
	}

public:
	CDiscord()
	{
		MainThreadId() = std::this_thread::get_id();
		ClearGameInfo();
	}

	~CDiscord() override
	{
		if(m_Connected)
			Disconnect();
	}

	void Update(bool Enabled) override
	{
		if(!OnMainThread())
			return;

		if(m_Enabled != Enabled)
		{
			if(!Enabled)
				Disconnect();
			m_Enabled = Enabled;
		}
		if(!m_Enabled)
			return;

		const int64_t Now = time_get();
		if(!m_Connected)
		{
			if(Now - m_LastConnectAttempt < time_freq() * RECONNECT_SECONDS)
				return;
			m_LastConnectAttempt = Now;
			TryConnect();
			if(!m_Connected)
				return;
		}

		Pump();
		if(!m_Connected)
			return;

		if(m_UpdateActivity && Now > m_LastActivityUpdate + time_freq() * ACTIVITY_UPDATE_SECONDS)
		{
			m_UpdateActivity = false;
			m_LastActivityUpdate = Now;
			SendActivity();
		}
	}

	void ClearGameInfo() override
	{
		m_Activity = SActivity();
		str_copy(m_Activity.m_aLargeImage, LargeImageKey(), sizeof(m_Activity.m_aLargeImage));
		str_copy(m_Activity.m_aLargeText, "BongureClient", sizeof(m_Activity.m_aLargeText));
		str_copy(m_Activity.m_aDetails, "Offline", sizeof(m_Activity.m_aDetails));
		m_Activity.m_StartTimestamp = time_timestamp();
		m_Activity.m_Instance = false;
		m_UpdateActivity = true;
	}

	void SetGameInfo(const CServerInfo &ServerInfo, bool Registered) override
	{
		m_Activity = SActivity();
		str_copy(m_Activity.m_aLargeImage, LargeImageKey(), sizeof(m_Activity.m_aLargeImage));
		str_copy(m_Activity.m_aLargeText, "BongureClient", sizeof(m_Activity.m_aLargeText));
		m_Activity.m_StartTimestamp = time_timestamp();
		m_Activity.m_Instance = true;

		str_copy(m_Activity.m_aDetails, ServerInfo.m_aName, sizeof(m_Activity.m_aDetails));
		str_copy(m_Activity.m_aState, ServerInfo.m_aMap, sizeof(m_Activity.m_aState));
		m_Activity.m_PartyCurrent = ServerInfo.m_NumClients;
		m_Activity.m_PartyMax = ServerInfo.m_MaxClients;

		UpdateServerIp(ServerInfo, Registered);
		m_UpdateActivity = true;
	}

	void UpdateServerInfo(const CServerInfo &ServerInfo) override
	{
		if(!m_Activity.m_Instance)
			return;

		UpdateServerIp(ServerInfo, m_Activity.m_aPartyId[0] != '\0');
		str_copy(m_Activity.m_aDetails, ServerInfo.m_aName, sizeof(m_Activity.m_aDetails));
		str_copy(m_Activity.m_aState, ServerInfo.m_aMap, sizeof(m_Activity.m_aState));
		m_Activity.m_PartyMax = ServerInfo.m_MaxClients;
		m_UpdateActivity = true;
	}

	void UpdatePlayerCount(int Count) override
	{
		if(!m_Activity.m_Instance)
			return;
		if(m_Activity.m_PartyCurrent == Count)
			return;
		m_Activity.m_PartyCurrent = Count;
		m_UpdateActivity = true;
	}

private:
	void UpdateServerIp(const CServerInfo &ServerInfo, bool Public)
	{
		if(str_length(ServerInfo.m_aAddress) < (int)sizeof(m_Activity.m_aJoinSecret))
			str_copy(m_Activity.m_aJoinSecret, ServerInfo.m_aAddress, sizeof(m_Activity.m_aJoinSecret));
		else
		{
			char aAddr[NETADDR_MAXSTRSIZE];
			net_addr_str(&ServerInfo.m_aAddresses[0], aAddr, sizeof(aAddr), true);
			str_copy(m_Activity.m_aJoinSecret, aAddr, sizeof(m_Activity.m_aJoinSecret));
		}

		if(!Public)
			return;

		char aPartyId[SHA256_MAXSTRSIZE];
		const SHA256_DIGEST PartyId = sha256(m_Activity.m_aJoinSecret, str_length(m_Activity.m_aJoinSecret));
		sha256_str(PartyId, aPartyId, sizeof(aPartyId));
		str_copy(m_Activity.m_aPartyId, aPartyId, sizeof(m_Activity.m_aPartyId));
	}
};

IDiscord *CreateDiscord()
{
	return new CDiscord();
}
// Bongure Client }
