// Bongure Client {
#include <windows.h>

#include <shellapi.h>

#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static const uint32_t SIG_EOCD = 0x06054b50;
static const uint32_t SIG_CDIR = 0x02014b50;
static const uint32_t SIG_LOCAL = 0x04034b50;

static const size_t MAX_ARCHIVE_BYTES = 512u * 1024u * 1024u;
static const uint64_t MAX_ENTRY_BYTES = 512ull * 1024ull * 1024ull;
static const size_t MAX_ENTRIES = 100000;

static uint16_t Read16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t Read32(const unsigned char *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

struct SEntry
{
	std::string m_Name;
	uint64_t m_CompressedSize = 0;
	uint64_t m_UncompressedSize = 0;
	uint16_t m_Method = 0;
	uint64_t m_LocalOffset = 0;
};

static bool IsSafeEntryName(const std::string &Name)
{
	if(Name.empty() || Name.size() > 512)
		return false;
	if(Name[0] == '/' || Name[0] == '\\')
		return false;
	if(Name.size() >= 2 && Name[1] == ':')
		return false;

	size_t Begin = 0;
	while(Begin < Name.size())
	{
		size_t End = Name.find_first_of("/\\", Begin);
		if(End == std::string::npos)
			End = Name.size();
		if(End - Begin == 2 && Name[Begin] == '.' && Name[Begin + 1] == '.')
			return false;
		Begin = End + 1;
	}
	return true;
}

static std::wstring Widen(const std::string &Utf8)
{
	if(Utf8.empty())
		return std::wstring();
	const int Need = MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), (int)Utf8.size(), nullptr, 0);
	if(Need <= 0)
		return std::wstring();
	std::wstring Out((size_t)Need, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), (int)Utf8.size(), Out.data(), Need);
	return Out;
}

static bool ReadFileBytes(const wchar_t *pPath, std::vector<unsigned char> &vOut)
{
	const HANDLE hFile = CreateFileW(pPath, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(hFile == INVALID_HANDLE_VALUE)
		return false;

	LARGE_INTEGER Size = {};
	if(!GetFileSizeEx(hFile, &Size) || Size.QuadPart <= 0 || (uint64_t)Size.QuadPart > MAX_ARCHIVE_BYTES)
	{
		CloseHandle(hFile);
		return false;
	}

	vOut.resize((size_t)Size.QuadPart);
	size_t Done = 0;
	while(Done < vOut.size())
	{
		const DWORD Chunk = (DWORD)((vOut.size() - Done) > 0x100000 ? 0x100000 : (vOut.size() - Done));
		DWORD Read = 0;
		if(!ReadFile(hFile, vOut.data() + Done, Chunk, &Read, nullptr) || Read == 0)
		{
			CloseHandle(hFile);
			return false;
		}
		Done += Read;
	}
	CloseHandle(hFile);
	return true;
}

static bool ReadCentralDirectory(const std::vector<unsigned char> &vZip, std::vector<SEntry> &vOut)
{
	if(vZip.size() < 22)
		return false;

	size_t Eocd = 0;
	bool Found = false;
	const size_t MaxComment = vZip.size() < 65557 ? vZip.size() : 65557;
	for(size_t Back = 22; Back <= MaxComment; ++Back)
	{
		const size_t Pos = vZip.size() - Back;
		if(Read32(&vZip[Pos]) == SIG_EOCD)
		{
			Eocd = Pos;
			Found = true;
			break;
		}
	}
	if(!Found)
		return false;

	const uint32_t Count = Read16(&vZip[Eocd + 10]);
	const uint32_t CdSize = Read32(&vZip[Eocd + 12]);
	const uint32_t CdOffset = Read32(&vZip[Eocd + 16]);
	if(Count == 0xffff || CdOffset == 0xffffffffu || CdSize == 0xffffffffu)
		return false;
	if(Count > MAX_ENTRIES)
		return false;
	if((uint64_t)CdOffset + CdSize > vZip.size())
		return false;

	size_t Pos = CdOffset;
	vOut.clear();
	vOut.reserve(Count);
	for(uint32_t i = 0; i < Count; ++i)
	{
		if(Pos + 46 > vZip.size() || Read32(&vZip[Pos]) != SIG_CDIR)
			return false;

		SEntry Entry;
		Entry.m_Method = Read16(&vZip[Pos + 10]);
		Entry.m_CompressedSize = Read32(&vZip[Pos + 20]);
		Entry.m_UncompressedSize = Read32(&vZip[Pos + 24]);
		const uint16_t NameLen = Read16(&vZip[Pos + 28]);
		const uint16_t ExtraLen = Read16(&vZip[Pos + 30]);
		const uint16_t CommentLen = Read16(&vZip[Pos + 32]);
		Entry.m_LocalOffset = Read32(&vZip[Pos + 42]);

		if(Pos + 46 + NameLen > vZip.size())
			return false;
		if(Entry.m_UncompressedSize > MAX_ENTRY_BYTES || Entry.m_CompressedSize > MAX_ENTRY_BYTES)
			return false;
		if(Entry.m_Method != 0 && Entry.m_Method != 8)
			return false;

		Entry.m_Name.assign((const char *)&vZip[Pos + 46], NameLen);
		for(char &Ch : Entry.m_Name)
		{
			if(Ch == '\\')
				Ch = '/';
		}

		Pos += 46u + NameLen + ExtraLen + CommentLen;
		if(Entry.m_Name.empty() || !IsSafeEntryName(Entry.m_Name))
			return false;
		vOut.push_back(std::move(Entry));
	}
	return true;
}

static void EnsureDirectories(const std::wstring &Path)
{
	for(size_t i = 0; i < Path.size(); ++i)
	{
		if(Path[i] != L'\\' && Path[i] != L'/')
			continue;
		const std::wstring Prefix = Path.substr(0, i);
		if(Prefix.empty() || (Prefix.size() == 2 && Prefix[1] == L':'))
			continue;
		CreateDirectoryW(Prefix.c_str(), nullptr);
	}
}

static bool WriteAll(HANDLE hFile, const unsigned char *pData, size_t Size)
{
	size_t Done = 0;
	while(Done < Size)
	{
		const DWORD Chunk = (DWORD)((Size - Done) > 0x100000 ? 0x100000 : (Size - Done));
		DWORD Written = 0;
		if(!WriteFile(hFile, pData + Done, Chunk, &Written, nullptr) || Written == 0)
			return false;
		Done += Written;
	}
	return true;
}

static bool ExtractEntry(const std::vector<unsigned char> &vZip, const SEntry &Entry, const std::wstring &DstPath)
{
	if(Entry.m_LocalOffset + 30 > vZip.size() || Read32(&vZip[(size_t)Entry.m_LocalOffset]) != SIG_LOCAL)
		return false;
	const uint16_t LocalNameLen = Read16(&vZip[(size_t)Entry.m_LocalOffset + 26]);
	const uint16_t LocalExtraLen = Read16(&vZip[(size_t)Entry.m_LocalOffset + 28]);
	const uint64_t DataOffset = Entry.m_LocalOffset + 30ull + LocalNameLen + LocalExtraLen;
	if(DataOffset >= vZip.size() || DataOffset + Entry.m_CompressedSize > vZip.size())
		return false;

	EnsureDirectories(DstPath);
	const HANDLE hFile = CreateFileW(DstPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(hFile == INVALID_HANDLE_VALUE)
		return false;

	const unsigned char *pSrc = &vZip[(size_t)DataOffset];
	bool Ok = true;

	if(Entry.m_Method == 0)
	{
		Ok = Entry.m_CompressedSize == Entry.m_UncompressedSize && WriteAll(hFile, pSrc, (size_t)Entry.m_CompressedSize);
	}
	else
	{
		z_stream Stream = {};
		if(inflateInit2(&Stream, -MAX_WBITS) != Z_OK)
		{
			CloseHandle(hFile);
			return false;
		}

		Stream.next_in = (Bytef *)pSrc;
		Stream.avail_in = (uInt)Entry.m_CompressedSize;

		std::vector<unsigned char> vOut(0x40000);
		uint64_t Total = 0;
		int Ret = Z_OK;
		do
		{
			Stream.next_out = vOut.data();
			Stream.avail_out = (uInt)vOut.size();
			Ret = inflate(&Stream, Z_NO_FLUSH);
			if(Ret != Z_OK && Ret != Z_STREAM_END && Ret != Z_BUF_ERROR)
			{
				Ok = false;
				break;
			}
			const size_t Produced = vOut.size() - Stream.avail_out;
			if(Produced > 0)
			{
				Total += Produced;
				if(Total > Entry.m_UncompressedSize || !WriteAll(hFile, vOut.data(), Produced))
				{
					Ok = false;
					break;
				}
			}
			else if(Ret == Z_BUF_ERROR)
			{
				Ok = false;
				break;
			}
		} while(Ret != Z_STREAM_END);

		inflateEnd(&Stream);
		if(Ok)
			Ok = Ret == Z_STREAM_END && Total == Entry.m_UncompressedSize;
	}

	CloseHandle(hFile);
	if(!Ok)
		DeleteFileW(DstPath.c_str());
	return Ok;
}

static bool ExtractArchive(const wchar_t *pArchive, const wchar_t *pDestDir)
{
	std::vector<unsigned char> vZip;
	if(!ReadFileBytes(pArchive, vZip))
		return false;

	std::vector<SEntry> vEntries;
	if(!ReadCentralDirectory(vZip, vEntries) || vEntries.empty())
		return false;

	for(const SEntry &Entry : vEntries)
	{
		const std::wstring Relative = Widen(Entry.m_Name);
		if(Relative.empty())
			return false;

		std::wstring Full(pDestDir);
		Full += L'\\';
		Full += Relative;
		for(wchar_t &Ch : Full)
		{
			if(Ch == L'/')
				Ch = L'\\';
		}

		if(Entry.m_Name.back() == '/')
		{
			EnsureDirectories(Full + L'\\');
			CreateDirectoryW(Full.c_str(), nullptr);
		}
		else if(!ExtractEntry(vZip, Entry, Full))
		{
			return false;
		}
	}
	return true;
}

static void CopyTree(const std::wstring &Src, const std::wstring &Dst)
{
	CreateDirectoryW(Dst.c_str(), nullptr);
	std::wstring Search(Src);
	Search += L"\\*";
	WIN32_FIND_DATAW Fd;
	HANDLE h = FindFirstFileW(Search.c_str(), &Fd);
	if(h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if(!wcscmp(Fd.cFileName, L".") || !wcscmp(Fd.cFileName, L".."))
			continue;
		const std::wstring S(Src + L"\\" + Fd.cFileName);
		const std::wstring D(Dst + L"\\" + Fd.cFileName);
		if(Fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			CopyTree(S, D);
		}
		else
		{
			SetFileAttributesW(D.c_str(), FILE_ATTRIBUTE_NORMAL);
			CopyFileW(S.c_str(), D.c_str(), FALSE);
		}
	} while(FindNextFileW(h, &Fd));
	FindClose(h);
}

static std::wstring StripFilename(const std::wstring &Path)
{
	const size_t Pos = Path.find_last_of(L"\\/");
	if(Pos == std::wstring::npos)
		return std::wstring();
	return Path.substr(0, Pos);
}

static std::wstring FindPayloadDir(const std::wstring &Root, const std::wstring &ExeName)
{
	const std::wstring Direct = Root + L"\\" + ExeName;
	if(GetFileAttributesW(Direct.c_str()) != INVALID_FILE_ATTRIBUTES)
		return Root;

	std::wstring Search(Root);
	Search += L"\\*";
	WIN32_FIND_DATAW Fd;
	HANDLE h = FindFirstFileW(Search.c_str(), &Fd);
	if(h == INVALID_HANDLE_VALUE)
		return Root;
	do
	{
		if(!wcscmp(Fd.cFileName, L".") || !wcscmp(Fd.cFileName, L".."))
			continue;
		if(!(Fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			continue;
		const std::wstring Sub = Root + L"\\" + Fd.cFileName;
		const std::wstring Candidate = Sub + L"\\" + ExeName;
		if(GetFileAttributesW(Candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
		{
			FindClose(h);
			return Sub;
		}
	} while(FindNextFileW(h, &Fd));
	FindClose(h);
	return Root;
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
	int Argc = 0;
	LPWSTR *pArgv = CommandLineToArgvW(GetCommandLineW(), &Argc);
	if(!pArgv || Argc < 5)
	{
		return 1;
	}

	const DWORD ClientPid = (DWORD)_wtoi(pArgv[1]);
	const std::wstring Archive = pArgv[2];
	const std::wstring InstallDir = pArgv[3];
	const std::wstring ExePath = pArgv[4];
	const std::wstring ExeName = StripFilename(ExePath).empty() ? std::wstring(L"BongureClient.exe") : ExePath.substr(ExePath.find_last_of(L"\\/") + 1);
	LocalFree(pArgv);

	const HANDLE hClient = OpenProcess(SYNCHRONIZE, FALSE, ClientPid);
	if(hClient)
	{
		WaitForSingleObject(hClient, 300 * 1000);
		CloseHandle(hClient);
	}

	wchar_t aTempPath[MAX_PATH];
	GetTempPathW(MAX_PATH, aTempPath);
	wchar_t aTempDir[MAX_PATH];
	GetTempFileNameW(aTempPath, L"bcu", 0, aTempDir);
	DeleteFileW(aTempDir);
	CreateDirectoryW(aTempDir, nullptr);

	bool Ok = ExtractArchive(Archive.c_str(), aTempDir);
	if(Ok)
	{
		const std::wstring Payload = FindPayloadDir(aTempDir, ExeName);
		CopyTree(Payload, InstallDir);
	}

	if(Ok)
	{
		STARTUPINFOW Si = {};
		Si.cb = sizeof(Si);
		PROCESS_INFORMATION Pi = {};
		std::wstring Command = L"\"" + ExePath + L"\"";
		if(CreateProcessW(ExePath.c_str(), Command.data(), nullptr, nullptr, FALSE, 0, nullptr, InstallDir.c_str(), &Si, &Pi))
		{
			CloseHandle(Pi.hProcess);
			CloseHandle(Pi.hThread);
		}
	}

	std::wstring Cleanup = L"cmd.exe /c ping 127.0.0.1 -n 3 > nul & rmdir /s /q \"" + std::wstring(aTempDir) + L"\" & del /f /q \"" + Archive + L"\"";
	STARTUPINFOW Si = {};
	Si.cb = sizeof(Si);
	PROCESS_INFORMATION Pi = {};
	if(CreateProcessW(nullptr, Cleanup.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &Si, &Pi))
	{
		CloseHandle(Pi.hProcess);
		CloseHandle(Pi.hThread);
	}

	return Ok ? 0 : 1;
}
// Bongure Client }
