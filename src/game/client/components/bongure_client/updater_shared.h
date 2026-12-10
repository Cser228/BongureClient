// Bongure Client {
#ifndef GAME_CLIENT_COMPONENTS_BONGURE_CLIENT_UPDATER_SHARED_H
#define GAME_CLIENT_COMPONENTS_BONGURE_CLIENT_UPDATER_SHARED_H

#include <base/str.h>
#include <base/time.h>

#include <engine/external/json-parser/json.h>
#include <engine/shared/json.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace BongureUpdater
{

inline const char *GithubReleasesUrl()
{
	return "https://api.github.com/repos/Cser228/BongureClient/releases?per_page=10";
}

inline const char *GithubLatestReleaseUrl()
{
	return "https://github.com/Cser228/BongureClient/releases/latest";
}

inline const char *ClientExecName()
{
#if defined(CONF_FAMILY_WINDOWS)
	return "BongureClient.exe";
#else
	return "BongureClient";
#endif
}

inline const char *UpdaterExecName()
{
#if defined(CONF_FAMILY_WINDOWS)
	return "bongure-updater.exe";
#else
	return "bongure-updater";
#endif
}

inline const char *UpdateArchivePath()
{
#if defined(CONF_FAMILY_WINDOWS)
	return "update/bongure-update.zip";
#else
	return "update/bongure-update.tar.xz";
#endif
}

inline bool EndsWithNoCase(const char *pStr, const char *pSuffix)
{
	if(!pStr || !pSuffix)
		return false;
	const int StrLen = str_length(pStr);
	const int SuffixLen = str_length(pSuffix);
	if(SuffixLen > StrLen)
		return false;
	return str_comp_nocase(pStr + StrLen - SuffixLen, pSuffix) == 0;
}

inline std::string ToLowerAscii(const char *pStr)
{
	std::string Lower;
	if(!pStr)
		return Lower;
	for(const unsigned char *p = reinterpret_cast<const unsigned char *>(pStr); *p != '\0'; ++p)
		Lower.push_back(static_cast<char>(std::tolower(*p)));
	return Lower;
}

inline void NormalizeVersionString(const char *pVersion, char *pBuf, int BufSize)
{
	if(BufSize <= 0)
		return;
	if(!pVersion)
	{
		pBuf[0] = '\0';
		return;
	}
	while(*pVersion != '\0' && std::isspace(static_cast<unsigned char>(*pVersion)))
		++pVersion;
	if((pVersion[0] == 'v' || pVersion[0] == 'V') && std::isdigit(static_cast<unsigned char>(pVersion[1])))
		++pVersion;
	str_copy(pBuf, pVersion, BufSize);
}

inline std::vector<int> ExtractVersionNumbers(const char *pVersion)
{
	std::vector<int> vNumbers;
	if(!pVersion)
		return vNumbers;

	int Current = -1;
	for(const unsigned char *p = reinterpret_cast<const unsigned char *>(pVersion); *p != '\0'; ++p)
	{
		if(std::isdigit(*p))
		{
			if(Current < 0)
				Current = 0;
			Current = Current * 10 + (*p - '0');
		}
		else if(Current >= 0)
		{
			vNumbers.push_back(Current);
			Current = -1;
		}
	}
	if(Current >= 0)
		vNumbers.push_back(Current);
	return vNumbers;
}

inline int CompareVersions(const char *pLeft, const char *pRight)
{
	char aLeft[64];
	char aRight[64];
	NormalizeVersionString(pLeft, aLeft, sizeof(aLeft));
	NormalizeVersionString(pRight, aRight, sizeof(aRight));

	const std::vector<int> vLeft = ExtractVersionNumbers(aLeft);
	const std::vector<int> vRight = ExtractVersionNumbers(aRight);
	const size_t Num = std::max(vLeft.size(), vRight.size());
	for(size_t i = 0; i < Num; ++i)
	{
		const int Left = i < vLeft.size() ? vLeft[i] : 0;
		const int Right = i < vRight.size() ? vRight[i] : 0;
		if(Left < Right)
			return -1;
		if(Left > Right)
			return 1;
	}
	return 0;
}

inline int ScoreArchiveAsset(const char *pAssetName)
{
	if(!pAssetName)
		return -1;

	const std::string Lower = ToLowerAscii(pAssetName);
	if(Lower.find("bongure") == std::string::npos)
		return -1;

#if defined(CONF_FAMILY_WINDOWS)
	if(!EndsWithNoCase(pAssetName, ".zip"))
		return -1;
	if(Lower.find("windows") == std::string::npos && Lower.find("win") == std::string::npos)
		return -1;
#elif defined(CONF_FAMILY_UNIX)
	if(!EndsWithNoCase(pAssetName, ".tar.xz"))
		return -1;
	if(Lower.find("linux") == std::string::npos)
		return -1;
#else
	return -1;
#endif

	if(Lower.find("debug") != std::string::npos ||
		Lower.find("symbols") != std::string::npos ||
		Lower.find("source") != std::string::npos)
		return -1;

	int Score = 100;

#if defined(CONF_FAMILY_WINDOWS)
	if(Lower == "bongureclient-windows.zip")
		Score += 200;
#elif defined(CONF_FAMILY_UNIX)
	if(Lower == "bongureclient-linux.tar.xz")
		Score += 200;
#endif

#if defined(CONF_ARCH_AMD64)
	if(Lower.find("x64") != std::string::npos || Lower.find("64") != std::string::npos || Lower.find("amd64") != std::string::npos)
		Score += 10;
#elif defined(CONF_ARCH_IA32)
	if(Lower.find("x86") != std::string::npos || Lower.find("32") != std::string::npos)
		Score += 10;
#endif

	return Score;
}

inline const char *ReleaseVersionString(const json_value *pJson)
{
	if(!pJson || pJson->type != json_object)
		return nullptr;
	const char *pVersion = json_string_get(json_object_get(pJson, "tag_name"));
	if(!pVersion)
		pVersion = json_string_get(json_object_get(pJson, "name"));
	return pVersion;
}

inline bool ParseReleaseObject(const json_value *pJson, char *pVersion, int VersionSize, char *pArchiveName, int ArchiveNameSize, char *pArchiveUrl, int ArchiveUrlSize)
{
	if(!pJson || pJson->type != json_object)
		return false;

	const char *pReleaseVersion = ReleaseVersionString(pJson);
	if(!pReleaseVersion)
		return false;

	const json_value *pAssets = json_object_get(pJson, "assets");
	if(!pAssets || pAssets->type != json_array)
		return false;

	int BestScore = -1;
	char aBestName[128] = "";
	char aBestUrl[2048] = "";

	for(int i = 0; i < json_array_length(pAssets); ++i)
	{
		const json_value *pAsset = json_array_get(pAssets, i);
		if(!pAsset || pAsset->type != json_object)
			continue;

		const char *pName = json_string_get(json_object_get(pAsset, "name"));
		const char *pUrl = json_string_get(json_object_get(pAsset, "browser_download_url"));
		const int Score = ScoreArchiveAsset(pName);
		if(!pName || !pUrl || Score < BestScore)
			continue;

		BestScore = Score;
		str_copy(aBestName, pName, sizeof(aBestName));
		str_copy(aBestUrl, pUrl, sizeof(aBestUrl));
	}

	if(BestScore < 0)
		return false;

	str_copy(pVersion, pReleaseVersion, VersionSize);
	str_copy(pArchiveName, aBestName, ArchiveNameSize);
	str_copy(pArchiveUrl, aBestUrl, ArchiveUrlSize);
	return true;
}

inline bool ParseLatestRelease(json_value *pJson, char *pVersion, int VersionSize, char *pArchiveName, int ArchiveNameSize, char *pArchiveUrl, int ArchiveUrlSize)
{
	if(!pJson)
		return false;

	if(pJson->type == json_object)
		return ParseReleaseObject(pJson, pVersion, VersionSize, pArchiveName, ArchiveNameSize, pArchiveUrl, ArchiveUrlSize);

	if(pJson->type == json_array)
	{
		const json_value *pBestRelease = nullptr;
		char aBestVersion[64] = "";
		for(int i = 0; i < json_array_length(pJson); ++i)
		{
			const json_value *pRelease = json_array_get(pJson, i);
			const char *pReleaseVersion = ReleaseVersionString(pRelease);
			if(!pReleaseVersion)
				continue;

			if(!pBestRelease || CompareVersions(pReleaseVersion, aBestVersion) > 0)
			{
				pBestRelease = pRelease;
				str_copy(aBestVersion, pReleaseVersion, sizeof(aBestVersion));
			}
		}

		if(pBestRelease)
			return ParseReleaseObject(pBestRelease, pVersion, VersionSize, pArchiveName, ArchiveNameSize, pArchiveUrl, ArchiveUrlSize);
	}

	return false;
}

inline void BuildReleasesUrl(char *pBuf, int BufSize)
{
	str_format(pBuf, BufSize, "%s&t=%lld", GithubReleasesUrl(), (long long)time_timestamp());
}

} // namespace BongureUpdater

#endif
// Bongure Client }
