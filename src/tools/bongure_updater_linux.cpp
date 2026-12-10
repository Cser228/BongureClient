// Bongure Client {
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const int WAIT_MAX_SECONDS = 300;

static bool ProcessAlive(pid_t Pid)
{
	return Pid > 0 && kill(Pid, 0) == 0;
}

static void WaitForProcessExit(pid_t Pid, bool WaitAliveOnly)
{
	if(Pid <= 0)
		return;

	if(!WaitAliveOnly)
	{
		int Status = 0;
		waitpid(Pid, &Status, 0);
		return;
	}

	const int Seconds = WaitAliveOnly ? WAIT_MAX_SECONDS : 0;
	for(int i = 0; i < Seconds * 10; ++i)
	{
		if(!ProcessAlive(Pid))
			return;
		usleep(100 * 1000);
	}
}

static bool RunShell(const char *pCommand)
{
	const pid_t Child = fork();
	if(Child == -1)
		return false;
	if(Child == 0)
	{
		execl("/bin/sh", "sh", "-c", pCommand, (char *)nullptr);
		_exit(127);
	}
	int Status = 0;
	if(waitpid(Child, &Status, 0) == -1)
		return false;
	return WIFEXITED(Status) && WEXITSTATUS(Status) == 0;
}

static bool CopyTree(const char *pSrc, const char *pDst)
{
	char aCommand[4096];
	snprintf(aCommand, sizeof(aCommand), "cp -a \"%s\"/. \"%s\"/", pSrc, pDst);
	return RunShell(aCommand);
}

static void EnsureExecutable(const char *pPath)
{
	if(pPath[0] == '\0')
		return;
	chmod(pPath, 0755);
}

int main(int argc, char **argv)
{
	if(argc < 5)
	{
		fprintf(stderr, "Usage: bongure-updater <pid> <archive> <install_dir> <exe>\n");
		return 1;
	}

	const pid_t ClientPid = (pid_t)atol(argv[1]);
	const std::string Archive = argv[2];
	const std::string InstallDir = argv[3];
	const std::string ExePath = argv[4];

	bool Ok = true;

	WaitForProcessExit(ClientPid, true);
	while(ProcessAlive(ClientPid))
	{
		sleep(1);
		if(ProcessAlive(ClientPid))
			continue;
		break;
	}

	char aTmpDir[] = "/tmp/bongure-update-XXXXXX";
	char *pTmp = mkdtemp(aTmpDir);
	if(!pTmp)
	{
		fprintf(stderr, "Failed to create temporary directory\n");
		Ok = false;
	}

	if(Ok)
	{
		char aCommand[4096];
		snprintf(aCommand, sizeof(aCommand), "tar -xf \"%s\" -C \"%s\"", Archive.c_str(), pTmp);
		if(!RunShell(aCommand))
		{
			fprintf(stderr, "Failed to extract archive\n");
			Ok = false;
		}
	}

	if(Ok)
	{
		std::string Source(pTmp);
		char aProbe[4096];
		snprintf(aProbe, sizeof(aProbe), "%s/%s", pTmp, "BongureClient");
		if(access(aProbe, F_OK) != 0)
		{
			snprintf(aProbe, sizeof(aProbe), "%s/bongureclient", pTmp);
			if(access(aProbe, F_OK) == 0)
				Source = aProbe;
		}
		(void)aProbe;

		if(!CopyTree(Source.c_str(), InstallDir.c_str()))
		{
			fprintf(stderr, "Failed to copy files\n");
			Ok = false;
		}
	}

	if(Ok)
	{
		EnsureExecutable(ExePath.c_str());

		char aUpdaterPath[4096];
		snprintf(aUpdaterPath, sizeof(aUpdaterPath), "%s/bongure-updater", InstallDir.c_str());
		EnsureExecutable(aUpdaterPath);

		char aCommand[4096];
		snprintf(aCommand, sizeof(aCommand), "cd \"%s\" && nohup \"%s\" >/dev/null 2>&1 &", InstallDir.c_str(), ExePath.c_str());
		RunShell(aCommand);
	}

	char aCommand[4096];
	snprintf(aCommand, sizeof(aCommand), "rm -rf \"%s\" \"%s\"", pTmp ? pTmp : "", Archive.c_str());
	RunShell(aCommand);

	return Ok ? 0 : 1;
}
// Bongure Client }
