// Bongure Client {
#include "updater.h"

#include "updater_shared.h"

#include <base/process.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/client/updater.h>
#include <engine/http.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/version.h>

#include <algorithm>

CBongureUpdater::CBongureUpdater() {
	m_pClient = nullptr;
	m_pStorage = nullptr;
	m_pHttp = nullptr;

	m_State = CLEAN;
	m_aStatus[0] = '\0';
	m_Percent = 0;
	m_aLatestVersion[0] = '\0';
	m_aArchiveName[0] = '\0';
	m_aArchiveUrl[0] = '\0';
	str_copy(m_aArchivePath, BongureUpdater::UpdateArchivePath(), sizeof(m_aArchivePath));
}

void CBongureUpdater::Init()
{
	m_pClient = Kernel()->RequestInterface<IClient>();
	m_pStorage = Kernel()->RequestInterface<IStorage>();
	m_pHttp = Kernel()->RequestInterface<IHttp>();

#if !defined(CONF_HEADLESS_CLIENT) && (defined(CONF_FAMILY_WINDOWS) || defined(CONF_FAMILY_UNIX))
	m_AutoCheckPending = true;
#endif
}

bool CBongureUpdater::IsSupportedPlatform()
{
#if defined(CONF_FAMILY_WINDOWS) || defined(CONF_FAMILY_UNIX)
	return true;
#else
	return false;
#endif
}

void CBongureUpdater::SetCurrentState(EUpdaterState NewState)
{
	const CLockScope LockScope(m_Lock);
	m_State = NewState;
}

void CBongureUpdater::SetStatus(const char *pStatus)
{
	const CLockScope LockScope(m_Lock);
	str_copy(m_aStatus, pStatus ? pStatus : "", sizeof(m_aStatus));
}

void CBongureUpdater::SetPercent(int Percent)
{
	const CLockScope LockScope(m_Lock);
	m_Percent = std::clamp(Percent, 0, 100);
}

IUpdater::EUpdaterState CBongureUpdater::GetCurrentState()
{
	const CLockScope LockScope(m_Lock);
	return m_State;
}

void CBongureUpdater::GetCurrentFile(char *pBuf, int BufSize)
{
	const CLockScope LockScope(m_Lock);
	str_copy(pBuf, m_aStatus, BufSize);
}

int CBongureUpdater::GetCurrentPercent()
{
	const CLockScope LockScope(m_Lock);
	return m_Percent;
}

const char *CBongureUpdater::GetLatestVersionString()
{
	return m_aLatestVersion;
}

const char *CBongureUpdater::GetStatus()
{
	const CLockScope LockScope(m_Lock);
	return m_aStatus;
}

void CBongureUpdater::ResetTask()
{
	if(m_pCurrentTask)
	{
		m_pCurrentTask->Abort();
		m_pCurrentTask = nullptr;
	}
	m_TaskKind = ETaskKind::NONE;
}

void CBongureUpdater::StartReleaseFetch()
{
	ResetTask();
	SetStatus("Checking latest release");
	SetPercent(0);
	SetCurrentState(GETTING_MANIFEST);

	char aUrl[512];
	BongureUpdater::BuildReleasesUrl(aUrl, sizeof(aUrl));

	m_TaskKind = ETaskKind::FETCH_RELEASE;
	m_pCurrentTask = HttpGet(aUrl);
	if(!m_pCurrentTask)
	{
		SetStatus("Failed to start update check");
		SetCurrentState(FAIL);
		return;
	}
	m_pCurrentTask->HeaderString("Accept", "application/vnd.github+json");
	m_pCurrentTask->HeaderString("User-Agent", "BongureClient-Updater");
	m_pCurrentTask->HeaderString("X-GitHub-Api-Version", "2022-11-28");
	m_pCurrentTask->HeaderString("Cache-Control", "no-cache");
	m_pCurrentTask->HeaderString("Pragma", "no-cache");
	m_pCurrentTask->Timeout(CTimeout{10000, 0, 500, 10});
	m_pCurrentTask->IpResolve(IPRESOLVE::V4);
	m_pCurrentTask->FailOnErrorStatus(false);
	m_pHttp->Run(m_pCurrentTask);
}

void CBongureUpdater::ParseReleaseTask()
{
	json_value *pJson = m_pCurrentTask ? m_pCurrentTask->ResultJson() : nullptr;
	if(!pJson)
	{
		SetStatus("Failed to parse release info");
		SetCurrentState(FAIL);
		return;
	}

	char aVersion[64] = "";
	char aArchiveName[128] = "";
	char aArchiveUrl[2048] = "";

	const bool Parsed = BongureUpdater::ParseLatestRelease(pJson, aVersion, sizeof(aVersion), aArchiveName, sizeof(aArchiveName), aArchiveUrl, sizeof(aArchiveUrl));
	json_value_free(pJson);

	if(!Parsed)
	{
		m_aLatestVersion[0] = '\0';
		m_aArchiveName[0] = '\0';
		m_aArchiveUrl[0] = '\0';
		SetStatus("No release with a suitable archive found");
		SetCurrentState(CLEAN);
		return;
	}

	if(BongureUpdater::CompareVersions(aVersion, BONGURE_CLIENT_VERSION) <= 0)
	{
		m_aLatestVersion[0] = '\0';
		m_aArchiveName[0] = '\0';
		m_aArchiveUrl[0] = '\0';
		SetStatus("No update available");
		SetCurrentState(CLEAN);
		return;
	}

	str_copy(m_aLatestVersion, aVersion, sizeof(m_aLatestVersion));
	str_copy(m_aArchiveName, aArchiveName, sizeof(m_aArchiveName));
	str_copy(m_aArchiveUrl, aArchiveUrl, sizeof(m_aArchiveUrl));
	SetStatus("Update available");
	SetCurrentState(VERSION_AVAILABLE);
}

void CBongureUpdater::StartArchiveDownload()
{
	ResetTask();
	str_copy(m_aArchivePath, BongureUpdater::UpdateArchivePath(), sizeof(m_aArchivePath));
	m_pStorage->RemoveBinaryFile(m_aArchivePath);

	SetStatus(m_aArchiveName);
	SetPercent(0);
	SetCurrentState(DOWNLOADING);

	m_TaskKind = ETaskKind::DOWNLOAD_ARCHIVE;
	m_pCurrentTask = HttpGetFile(m_aArchiveUrl, m_pStorage, m_aArchivePath, IStorage::TYPE_ABSOLUTE);
	if(!m_pCurrentTask)
	{
		SetStatus("Failed to start download");
		SetCurrentState(FAIL);
		return;
	}
	m_pCurrentTask->HeaderString("User-Agent", "BongureClient-Updater");
	m_pCurrentTask->Timeout(CTimeout{10000, 0, 500, 10});
	m_pCurrentTask->IpResolve(IPRESOLVE::V4);
	m_pHttp->Run(m_pCurrentTask);
}

bool CBongureUpdater::LaunchApplyScriptAndQuit()
{
	char aArchivePath[IO_MAX_PATH_LENGTH];
	char aUpdaterPath[IO_MAX_PATH_LENGTH];
	char aInstallDir[IO_MAX_PATH_LENGTH];
	char aExePath[IO_MAX_PATH_LENGTH];
	char aPid[32];

	m_pStorage->GetBinaryPath(m_aArchivePath, aArchivePath, sizeof(aArchivePath));
	if(!m_pStorage->FileExists(m_aArchivePath, IStorage::TYPE_SAVE) && !m_pStorage->FileExists(aArchivePath, IStorage::TYPE_ABSOLUTE))
	{
		SetStatus("Downloaded archive missing");
		return false;
	}

	m_pStorage->GetBinaryPathAbsolute(BongureUpdater::UpdaterExecName(), aUpdaterPath, sizeof(aUpdaterPath));
	if(!m_pStorage->FileExists(aUpdaterPath, IStorage::TYPE_ABSOLUTE))
	{
		SetStatus("Updater executable missing");
		return false;
	}

	m_pStorage->GetBinaryPathAbsolute(BongureUpdater::ClientExecName(), aExePath, sizeof(aExePath));
	str_copy(aInstallDir, aExePath, sizeof(aInstallDir));
	for(int i = str_length(aInstallDir) - 1; i >= 0; --i)
	{
		if(aInstallDir[i] == '/' || aInstallDir[i] == '\\')
		{
			aInstallDir[i] = '\0';
			break;
		}
	}

	str_format(aPid, sizeof(aPid), "%d", process_id());
	const char *apArguments[] = {aPid, aArchivePath, aInstallDir, aExePath};

	if(process_execute(aUpdaterPath, EShellExecuteWindowState::FOREGROUND, apArguments, std::size(apArguments)) == INVALID_PROCESS)
	{
		SetStatus("Failed to launch updater");
		return false;
	}

	m_pClient->Quit();
	return true;
}

void CBongureUpdater::CheckForUpdate()
{
	StartUpdateCheck();
}

bool CBongureUpdater::StartUpdateCheck()
{
	const EUpdaterState State = GetCurrentState();
	if(State == GETTING_MANIFEST || State == DOWNLOADING)
		return false;

	if(!IsSupportedPlatform())
		return false;

	m_aLatestVersion[0] = '\0';
	m_aArchiveName[0] = '\0';
	m_aArchiveUrl[0] = '\0';
	StartReleaseFetch();
	return true;
}

void CBongureUpdater::InitiateUpdate()
{
	const EUpdaterState State = GetCurrentState();
	if(State == GETTING_MANIFEST || State == DOWNLOADING)
		return;

	if((State == VERSION_AVAILABLE || State == FAIL) && m_aArchiveUrl[0] != '\0')
	{
		StartArchiveDownload();
		return;
	}

	CheckForUpdate();
}

void CBongureUpdater::ApplyUpdateAndRestart()
{
	if(GetCurrentState() != NEED_RESTART)
		return;

	if(!LaunchApplyScriptAndQuit())
		SetCurrentState(FAIL);
}

void CBongureUpdater::Update()
{
	if(m_AutoCheckPending && m_pHttp && GetCurrentState() == CLEAN)
	{
		m_AutoCheckPending = false;
		if(g_Config.m_BcAutoUpdate)
			CheckForUpdate();
	}

	if(!m_pCurrentTask)
		return;

	if(!m_pCurrentTask->Done())
	{
		if(GetCurrentState() == DOWNLOADING)
			SetPercent(m_pCurrentTask->Progress());
		return;
	}

	if(m_pCurrentTask->State() != EHttpState::DONE || m_pCurrentTask->StatusCode() >= 400)
	{
		ResetTask();
		SetStatus("Update check failed");
		SetCurrentState(FAIL);
		return;
	}

	if(m_TaskKind == ETaskKind::FETCH_RELEASE)
	{
		ParseReleaseTask();
		ResetTask();
		return;
	}

	if(m_TaskKind == ETaskKind::DOWNLOAD_ARCHIVE)
	{
		ResetTask();
		SetPercent(100);
		SetStatus(m_aArchiveName[0] != '\0' ? m_aArchiveName : "update");
		SetCurrentState(NEED_RESTART);
	}
}
// Bongure Client }
