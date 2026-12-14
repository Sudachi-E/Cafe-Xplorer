#include "RarExtractor.hpp"

#include "../unrar/rar.hpp"
#include "../unrar/dll.hpp"

#include <algorithm>
#include <cstring>

#include <sys/stat.h>

namespace {

struct ProgressState {
    const std::function<void(const std::string&, uint64_t, uint64_t)>* progress = nullptr;
    std::string currentFile;
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
};

int RarCallback(UINT message, LPARAM userData, LPARAM param1, LPARAM param2) {
    (void)param1;

    if (message == UCM_PROCESSDATA) {
        auto* state = reinterpret_cast<ProgressState*>(userData);
        if (state != nullptr) {
            state->bytesDone += static_cast<uint64_t>(param2);
            if (state->progress != nullptr) {
                (*state->progress)(state->currentFile, state->bytesDone, state->bytesTotal);
            }
        }
    }

    return 1;
}

std::string BaseName(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    return (lastSlash == std::string::npos) ? path : path.substr(lastSlash + 1);
}

const char* ErrorText(int code) {
    switch (code) {
        case ERAR_END_ARCHIVE:      return "the archive ended unexpectedly";
        case ERAR_NO_MEMORY:        return "there is not enough memory";
        case ERAR_BAD_DATA:         return "the file data is damaged";
        case ERAR_BAD_ARCHIVE:      return "this is not a valid RAR archive";
        case ERAR_UNKNOWN_FORMAT:   return "the RAR format is not recognised";
        case ERAR_EOPEN:            return "the archive could not be opened";
        case ERAR_ECREATE:          return "a file could not be created";
        case ERAR_ECLOSE:           return "the archive could not be closed";
        case ERAR_EREAD:            return "the archive could not be read";
        case ERAR_EWRITE:           return "data could not be written";
        case ERAR_MISSING_PASSWORD: return "the archive is password protected";
        case ERAR_BAD_PASSWORD:     return "the archive password is incorrect";
        case ERAR_LARGE_DICT:       return "the archive needs more memory than is available";
        default:                    return "an unknown error occurred";
    }
}

// Some archives separate path components with backslashes.
std::string NormalizeEntryName(const char* rawName) {
    std::string name = (rawName != nullptr) ? rawName : "";
    std::replace(name.begin(), name.end(), '\\', '/');
    while (!name.empty() && name.back() == '/') {
        name.pop_back();
    }
    return name;
}

// A null selection means the whole archive.
bool MatchesSelection(const std::string& name, const std::string* selection) {
    if (selection == nullptr) {
        return true;
    }
    if (name == *selection) {
        return true;
    }
    return name.size() > selection->size()
        && name.compare(0, selection->size(), *selection) == 0
        && name[selection->size()] == '/';
}

// unrar writes the name given to it without its own path checks, so a relative
// name is checked here before it becomes an output path.
bool IsSafeRelativeName(const std::string& name) {
    size_t position = 0;
    while (position <= name.size()) {
        size_t nextSlash = name.find('/', position);
        std::string part = (nextSlash == std::string::npos)
            ? name.substr(position) : name.substr(position, nextSlash - position);

        if (part.empty() || part == "." || part == ".."
            || part.find(':') != std::string::npos) {
            return false;
        }

        if (nextSlash == std::string::npos) {
            break;
        }
        position = nextSlash + 1;
    }

    return true;
}

bool ExtractRarSelection(const std::string& archiveRealPath, const std::string& destinationRealDir,
                         const std::string* selection,
                         const std::function<void(const std::string&, uint64_t, uint64_t)>& progress,
                         std::string& error) {
    ProgressState state;
    state.progress = &progress;

    std::string destination = destinationRealDir;
    if (!destination.empty() && destination.back() != '/') {
        destination += "/";
    }

    // First pass: headers only, to know how many bytes will be written.
    try {
        RAROpenArchiveDataEx listData;
        std::memset(&listData, 0, sizeof(listData));
        listData.ArcName = const_cast<char*>(archiveRealPath.c_str());
        listData.OpenMode = RAR_OM_LIST;

        HANDLE listHandle = RAROpenArchiveEx(&listData);
        if (listHandle == nullptr) {
            error = std::string("The archive could not be opened: ") + ErrorText(listData.OpenResult);
            return false;
        }

        size_t matchedEntries = 0;
        RARHeaderDataEx header;
        std::memset(&header, 0, sizeof(header));
        while (RARReadHeaderEx(listHandle, &header) == 0) {
            if (MatchesSelection(NormalizeEntryName(header.FileName), selection)) {
                matchedEntries++;
                if ((header.Flags & RHDF_DIRECTORY) == 0) {
                    state.bytesTotal += (static_cast<uint64_t>(header.UnpSizeHigh) << 32)
                                      | static_cast<uint64_t>(header.UnpSize);
                }
            }
            if (RARProcessFile(listHandle, RAR_SKIP, nullptr, nullptr) != 0) {
                break;
            }
        }
        RARCloseArchive(listHandle);

        if (selection != nullptr && matchedEntries == 0) {
            error = "The selected item is not in the archive.";
            return false;
        }
    } catch (...) {
        error = "The archive could not be read.";
        return false;
    }

    // The selected item goes directly into the destination folder, so the path
    // it has above it inside the archive is dropped.
    size_t stripLength = 0;
    if (selection != nullptr) {
        size_t lastSlash = selection->find_last_of('/');
        stripLength = (lastSlash == std::string::npos) ? 0 : lastSlash + 1;
    }

    // The archive is readable, so the folder can be created now.
    struct stat destinationStat;
    if (stat(destinationRealDir.c_str(), &destinationStat) != 0) {
        if (mkdir(destinationRealDir.c_str(), 0777) != 0) {
            error = "The destination folder could not be created.";
            return false;
        }
    } else if (!S_ISDIR(destinationStat.st_mode)) {
        error = "The destination folder could not be created.";
        return false;
    }

    // Second pass: extract the selected entries below the destination folder.
    try {
        RAROpenArchiveDataEx data;
        std::memset(&data, 0, sizeof(data));
        data.ArcName = const_cast<char*>(archiveRealPath.c_str());
        data.OpenMode = RAR_OM_EXTRACT;
        data.Callback = RarCallback;
        data.UserData = reinterpret_cast<LPARAM>(&state);

        HANDLE handle = RAROpenArchiveEx(&data);
        if (handle == nullptr) {
            error = std::string("The archive could not be opened: ") + ErrorText(data.OpenResult);
            return false;
        }

        bool success = true;
        int readResult = ERAR_END_ARCHIVE;
        RARHeaderDataEx header;
        std::memset(&header, 0, sizeof(header));

        while ((readResult = RARReadHeaderEx(handle, &header)) == 0) {
            const std::string entryName = NormalizeEntryName(header.FileName);

            if (!MatchesSelection(entryName, selection)) {
                if (RARProcessFile(handle, RAR_SKIP, nullptr, nullptr) != 0) {
                    error = "The archive could not be read.";
                    success = false;
                    break;
                }
                continue;
            }

            state.currentFile = BaseName(entryName);

            std::string targetPath;
            char* targetName = nullptr;
            if (selection != nullptr) {
                std::string relativeName = (stripLength < entryName.size())
                    ? entryName.substr(stripLength) : std::string();
                if (!IsSafeRelativeName(relativeName)) {
                    error = "The archive contains an unsafe path: " + entryName;
                    success = false;
                    break;
                }

                targetPath = destination + relativeName;
                targetName = targetPath.data();
            }

            int processResult = RARProcessFile(handle, RAR_EXTRACT,
                                              const_cast<char*>(destination.c_str()), targetName);
            if (processResult != 0) {
                error = "Could not extract " + state.currentFile + ": " + ErrorText(processResult);
                success = false;
                break;
            }
        }

        if (success && readResult != ERAR_END_ARCHIVE) {
            error = std::string("The archive could not be read: ") + ErrorText(readResult);
            success = false;
        }

        RARCloseArchive(handle);
        return success;
    } catch (...) {
        error = "The archive could not be extracted.";
        return false;
    }
}

}

namespace ArchiveExtractor {

bool ListRarArchive(const std::string& archiveRealPath, std::vector<Entry>& entries,
                    std::string& error) {
    entries.clear();

    try {
        RAROpenArchiveDataEx data;
        std::memset(&data, 0, sizeof(data));
        data.ArcName = const_cast<char*>(archiveRealPath.c_str());
        data.OpenMode = RAR_OM_LIST;

        HANDLE handle = RAROpenArchiveEx(&data);
        if (handle == nullptr) {
            error = std::string("The archive could not be opened: ") + ErrorText(data.OpenResult);
            return false;
        }

        RARHeaderDataEx header;
        std::memset(&header, 0, sizeof(header));
        while (RARReadHeaderEx(handle, &header) == 0) {
            Entry entry;
            entry.path = header.FileName;
            std::replace(entry.path.begin(), entry.path.end(), '\\', '/');
            while (!entry.path.empty() && entry.path.back() == '/') {
                entry.path.pop_back();
            }
            entry.isDirectory = (header.Flags & RHDF_DIRECTORY) != 0;
            entry.dosDateTime = header.FileTime;
            if (!entry.isDirectory) {
                entry.size = (static_cast<uint64_t>(header.UnpSizeHigh) << 32)
                           | static_cast<uint64_t>(header.UnpSize);
            }
            if (!entry.path.empty()) {
                entries.push_back(entry);
            }

            if (RARProcessFile(handle, RAR_SKIP, nullptr, nullptr) != 0) {
                break;
            }
        }

        RARCloseArchive(handle);
    } catch (...) {
        error = "The archive could not be read.";
        return false;
    }

    if (entries.empty()) {
        error = "The RAR archive is empty or damaged.";
        return false;
    }

    return true;
}

bool ExtractRarArchive(const std::string& archiveRealPath, const std::string& destinationRealDir,
                       const std::function<void(const std::string&, uint64_t, uint64_t)>& progress,
                       std::string& error) {
    return ExtractRarSelection(archiveRealPath, destinationRealDir, nullptr, progress, error);
}

bool ExtractRarEntry(const std::string& archiveRealPath, const std::string& entryPath,
                     const std::string& destinationRealDir,
                     const std::function<void(const std::string&, uint64_t, uint64_t)>& progress,
                     std::string& error) {
    std::string selection = NormalizeEntryName(entryPath.c_str());
    if (selection.empty()) {
        error = "No archive item was selected.";
        return false;
    }
    return ExtractRarSelection(archiveRealPath, destinationRealDir, &selection, progress, error);
}

}
