// The Nintendo Switch (homebrew: libnx): files from the .nro's RomFS ("romfs:/", the game's cooked assets and scripts)
// or the SD card, threads and mutexes through newlib's pthreads, the main loop through the applet's.
#if PLATFORM_SWITCH

#include "System/System.h"

#include "Engine.h"
#include "Renderer.h"
#include "Log.h"
#include "Input/Input.h"
#include "InputDevices.h"
#include "Constants.h"

#include "System/Switch/SwitchInclude.h"

#include <unistd.h>
#include <malloc.h>
#include <pthread.h>
#include <sys/time.h>

#define ENABLE_SYSTEM_CONSOLE 0

static bool sRomfsInit = false;

void SYS_Initialize()
{
    if (!sRomfsInit)
    {
        romfsInit();
        sRomfsInit = true;
    }

    GetEngineState()->mSystem.mRomfsMounted = sRomfsInit;

    // (the screen: drawn at 1280 x 720, handheld's own; docked, the console scales it to the TV. OpenGL itself comes up
    // in GFX_Initialize: EGL on the default window)
    EngineState* engine = GetEngineState();
    engine->mWindowWidth = 1280;
    engine->mWindowHeight = 720;

    GetEngineState()->mSystem.mDocked = (appletGetOperationMode() == AppletOperationMode_Console);

#if ENABLE_SYSTEM_CONSOLE
    socketInitializeDefault();
    nxlinkStdio();              // (printf to the PC's nxlink, when the .nro was sent with nxlink -s)
#endif
}


std::string SYS_GetFileName(const std::string& relativePath)
{
    size_t slash = relativePath.find_last_of("/\\");
    size_t start = (slash == std::string::npos) ? 0 : slash + 1;

    // Strip extension (last '.' after the last slash)
    size_t dot = relativePath.find_last_of('.');
    if (dot == std::string::npos || dot < start) {
        dot = relativePath.size(); // no extension
    }

    return relativePath.substr(start, dot - start);
}
void SYS_Shutdown()
{
    if (sRomfsInit)
    {
        romfsExit();
        sRomfsInit = false;
    }
}

void SYS_Update()
{
    SystemState& system = GetEngineState()->mSystem;
    system.mDocked = (appletGetOperationMode() == AppletOperationMode_Console);

    GetEngineState()->mQuit = !appletMainLoop();
}

// Files
bool SYS_DoesFileExist(const char* path, bool isAsset)
{
    if (!sRomfsInit)
    {
        romfsInit();
        sRomfsInit = true;
    }

    struct stat info;
    bool exists = false;

    // First check in romfs
    std::string romfsPath = path;

    if (isAsset)
    {
        romfsPath = "romfs:/" + romfsPath;
    }

    int32_t retStatus = stat(romfsPath.c_str(), &info);

    if (retStatus == 0)
    {
        // If the file is actually a directory, than return false.
        exists = !(info.st_mode & S_IFDIR);
    }
    else
    {
        // Second, check in normal filepath
        retStatus = stat(path, &info);

        if (retStatus == 0)
        {
            exists = !(info.st_mode & S_IFDIR);
        }
    }

    return exists;
}

void SYS_AcquireFileData(const char* path, bool isAsset, int32_t maxSize, char*& outData, uint32_t& outSize)
{
    if (!sRomfsInit)
    {
        romfsInit();
        sRomfsInit = true;
    }

    outData = nullptr;
    outSize = 0;

    // First try romfs path
    std::string romfsPath = path;

    if (isAsset)
    {
        romfsPath = "romfs:/" + romfsPath;
    }

    FILE* file = fopen(romfsPath.c_str(), "rb");

    if (file == nullptr)
    {
        // Second, try normal file path
        file = fopen(path, "rb");
    }

    if (file != nullptr)
    {
        int32_t fileSize = 0;
        fseek(file, 0, SEEK_END);
        fileSize = ftell(file);
        fseek(file, 0, SEEK_SET);

        if (maxSize > 0)
        {
            fileSize = glm::min(fileSize, maxSize);
        }

        outData = (char*)malloc(fileSize);
        outSize = uint32_t(fileSize);
        fread(outData, fileSize, 1, file);

        fclose(file);
        file = nullptr;
    }
    else
    {
        LogError("Failed to open file: %s", path);
    }
}

void SYS_ReleaseFileData(char* data)
{
    if (data != nullptr)
    {
        free(data);
    }
}

bool SYS_ReadFileRange(const char* path, bool isAsset, uint32_t offset, uint32_t size, char* outData)
{
    FILE* file = nullptr;

    if (isAsset)
    {
        std::string romfsPath = std::string("romfs:/") + path;
        file = fopen(romfsPath.c_str(), "rb");
    }

    if (file == nullptr)
    {
        file = fopen(path, "rb");
    }

    if (file == nullptr)
    {
        return false;
    }

    bool success = (fseek(file, long(offset), SEEK_SET) == 0) &&
                   (fread(outData, 1, size, file) == size);

    fclose(file);
    return success;
}

std::string SYS_GetCurrentDirectoryPath()
{
    char path[MAX_PATH_SIZE] = {};
    getcwd(path, MAX_PATH_SIZE);
    return std::string(path) + "/";
}

std::string SYS_GetAbsolutePath(const std::string& relativePath)
{
    std::string absPath;
    char* resolvedPath = realpath(relativePath.c_str(), nullptr);
    if (resolvedPath != nullptr)
    {
        absPath = resolvedPath;
        free(resolvedPath);
    }

    if (absPath != "" && DoesDirExist(absPath.c_str()))
        absPath += "/";

    return absPath;
}

void SYS_SetWorkingDirectory(const std::string& dirPath)
{
    chdir(dirPath.c_str());
}

bool SYS_CreateDirectory(const char* dirPath)
{
    return (mkdir(dirPath, 0777) == 0);
}

void SYS_RemoveDirectory(const char* dirPath)
{

}

void SYS_RemoveFile(const char* path)
{
    remove(path);
}

bool SYS_Rename(const char* oldPath, const char* newPath)
{
    return (rename(oldPath, newPath) == 0);
}

void SYS_OpenDirectory(const std::string& dirPath, DirEntry& outDirEntry)
{
    strncpy(outDirEntry.mDirectoryPath, dirPath.c_str(), MAX_PATH_SIZE);

    outDirEntry.mDir = opendir(dirPath.c_str());
    if (outDirEntry.mDir == nullptr)
    {
        LogError("Could not open directory.");
        closedir(outDirEntry.mDir);
        return;
    }

    dirent* ent = readdir(outDirEntry.mDir);
    if (ent == nullptr)
    {
        outDirEntry.mValid = false;
    }
    else
    {
        memcpy(outDirEntry.mFilename, ent->d_name, MAX_PATH_SIZE);

        struct stat statbuf;
        std::string fullPath = dirPath + outDirEntry.mFilename;
        stat(fullPath.c_str(), &statbuf);

        outDirEntry.mDirectory = S_ISDIR(statbuf.st_mode);
        outDirEntry.mValid = true;
    }
}

void SYS_IterateDirectory(DirEntry& dirEntry)
{
    dirent* ent = readdir(dirEntry.mDir);
    if (ent == nullptr)
    {
        dirEntry.mValid = false;
    }
    else
    {
        memcpy(dirEntry.mFilename, ent->d_name, MAX_PATH_SIZE);

        struct stat statbuf;
        std::string fullPath = std::string(dirEntry.mDirectoryPath) + dirEntry.mFilename;
        stat(fullPath.c_str(), &statbuf);

        dirEntry.mDirectory = S_ISDIR(statbuf.st_mode);
        dirEntry.mValid = true;
    }
}

std::string SYS_GetOctavePath()
{
    return "";
}
std::string SYS_GetExecutablePath()
{
    return "";
}
void SYS_CloseDirectory(DirEntry& dirEntry)
{
    closedir(dirEntry.mDir);
    dirEntry.mDir = nullptr;
}

std::vector<std::string> SYS_OpenFileDialog()
{
    return {};
}

std::string SYS_SaveFileDialog()
{
    return "";
}

std::string SYS_SelectFolderDialog()
{
    return "";
}

// Threads
ThreadObject* SYS_CreateThread(ThreadFuncFP func, void* arg)
{
    ThreadObject* retThread = new ThreadObject();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    if (pthread_create(retThread, &attr, func, arg) != 0)
    {
        LogError("Failed to create Thread");
    }
    pthread_attr_destroy(&attr);
    return retThread;
}

void SYS_JoinThread(ThreadObject* thread)
{
    pthread_join(*thread, nullptr);
}

void SYS_DestroyThread(ThreadObject* thread)
{
    delete thread;
}

MutexObject* SYS_CreateMutex()
{
    MutexObject* retMutex = new MutexObject();
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);      // (as the other platforms' locks: re-entrant)
    if (pthread_mutex_init(retMutex, &attr) != 0)
    {
        LogError("Failed to create Mutex");
    }
    pthread_mutexattr_destroy(&attr);
    return retMutex;
}

void SYS_LockMutex(MutexObject* mutex)
{
    pthread_mutex_lock(mutex);
}

void SYS_UnlockMutex(MutexObject* mutex)
{
    pthread_mutex_unlock(mutex);
}

void SYS_DestroyMutex(MutexObject* mutex)
{
    pthread_mutex_destroy(mutex);
    delete mutex;
}

void SYS_Sleep(uint32_t milliseconds)
{
    svcSleepThread(int64_t(milliseconds) * 1000 * 1000);
}

// Time
uint64_t SYS_GetTimeMicroseconds()
{
    return armTicksToNs(armGetSystemTick()) / 1000;
}

// Process
void SYS_Exec(const char* cmd, std::string* output)
{

}
void SYS_CopyDirectory(const char* sourceDir, const char* destDir)
{

}

bool SYS_CopyDirectoryRecursive(const std::string& sourceDir,
                                const std::string& destDir)
{
    return false;
}

void SYS_CopyFile(const char* sourcePath, const char* destPath)
{

}

void SYS_MoveDirectory(const char* sourceDir, const char* destDir)
{

}

void SYS_MoveFile(const char* sourcePath, const char* destPath)
{

}
// Memory
void* SYS_AlignedMalloc(uint32_t size, uint32_t alignment)
{
    return memalign(alignment, size);
}

void SYS_AlignedFree(void* pointer)
{
    OCT_ASSERT(pointer != nullptr);
    free(pointer);
}

std::vector<MemoryStat> SYS_GetMemoryStats()
{
    std::vector<MemoryStat> stats;
    uint64_t total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);

    MemoryStat stat;
    stat.mName = "Main";
    stat.mBytesFree = (total > used) ? (total - used) : 0;
    stat.mBytesAllocated = used;
    stats.push_back(stat);
    return stats;
}

bool SYS_ReadSave(const char* saveName, Stream& outStream)
{
    bool success = false;

    if (GetEngineState()->mProjectDirectory != "")
    {
        if (SYS_DoesSaveExist(saveName))
        {
            std::string savePath = GetEngineState()->mProjectDirectory + "Saves/" + saveName;
            outStream.ReadFile(savePath.c_str(), false);
            success = true;
        }
        else
        {
            LogError("Failed to read save.");
        }
    }
    else
    {
        LogError("Failed to read save. Project directory is unset.");
    }

    return success;
}

bool SYS_WriteSave(const char* saveName, Stream& stream)
{
    bool success = false;
    
    if (GetEngineState()->mProjectDirectory != "")
    {
        std::string saveDir = GetEngineState()->mProjectDirectory + "Saves";

        // In the embedded case, might need to create a Project directory
        if (!DoesDirExist(GetEngineState()->mProjectDirectory.c_str()))
        {
            SYS_CreateDirectory(GetEngineState()->mProjectDirectory.c_str());
        }
        
        bool saveDirExists = DoesDirExist(saveDir.c_str());

        if (!saveDirExists)
        {
            saveDirExists = SYS_CreateDirectory(saveDir.c_str());
        }

        if (saveDirExists)
        {
            std::string savePath = saveDir + "/" + saveName;
            stream.WriteFile(savePath.c_str());
            success = true;
            LogDebug("Save written: %s (%d bytes)", saveName, stream.GetSize());
        }
        else
        {
            LogError("Failed to open Saves directory");
        }
    }
    else
    {
        LogError("Failed to write save");
    }

    return success;
}

bool SYS_DoesSaveExist(const char* saveName)
{
    bool exists = false;

    if (GetEngineState()->mProjectDirectory != "")
    {
        std::string savePath = GetEngineState()->mProjectDirectory + "Saves/" + saveName;

        FILE* file = fopen(savePath.c_str(), "rb");

        if (file != nullptr)
        {
            exists = true;
            fclose(file);
            file = nullptr;
        }
    }


    return exists;
}

bool SYS_DeleteSave(const char* saveName)
{
    bool success = false;

    if (GetEngineState()->mProjectDirectory != "")
    {
        std::string savePath = GetEngineState()->mProjectDirectory + "Saves/" + saveName;
        SYS_RemoveFile(savePath.c_str());
        success = true;
    }

    return success;
}

void SYS_UnmountMemoryCard()
{

}

// Clipboard
void SYS_SetClipboardText(const std::string& str)
{

}

std::string SYS_GetClipboardText()
{
    return "";
}

// Misc
void SYS_Log(LogSeverity severity, const char* format, va_list arg)
{
    char buffer[256];
    vsnprintf(buffer, 256, format, arg);

    std::string outStr = buffer;
    outStr += "\n";

    svcOutputDebugString(outStr.data(), outStr.size());
#if ENABLE_SYSTEM_CONSOLE
    fputs(outStr.c_str(), stdout);
#endif
}

void SYS_Assert(const char* exprString, const char* fileString, uint32_t lineNumber)
{
    const char* fileName = strrchr(fileString, '/') ? strrchr(fileString, '/') + 1 : fileString;
    char str[256];
    snprintf(str, 256, "[Assert] %s, %s, line %d", exprString, fileName, lineNumber);

    SYS_Alert(str);
}

void SYS_Alert(const char* message)
{
    LogError("%s", message);
}

void SYS_UpdateConsole()
{
#if 0
    // How do you disable the console??
    if (GetEngineState()->mConsoleMode)
    {
        LogDebug("Enabling console");
        consoleSelect(&GetEngineState()->mSystem.mPrintConsole);
    }
    else
    {
        LogDebug("Disabling console");
        consoleSelect(nullptr);
    }
#endif
}

int32_t SYS_GetPlatformTier()
{
    return 2;           // (the Switch: well beyond the 3DS's two)
}

void SYS_SetWindowTitle(const char* title)
{

}

bool SYS_DoesWindowHaveFocus()
{
    return true;
}

void SYS_SetScreenOrientation(ScreenOrientation orientation)
{

}

ScreenOrientation SYS_GetScreenOrientation()
{
    return ScreenOrientation::Landscape;
}

void SYS_SetFullscreen(bool fullscreen)
{

}

bool SYS_IsFullscreen()
{
    return true;
}

void SYS_ExplorerOpenDirectory(const std::string& dirPath)
{
}

#endif