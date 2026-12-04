/*
 * @Author: Yan Dongbao
 * @Date: 2024-10-30 16:58:40
 * @Descripttion:
 * @LastEditors: Yan Dongbao
 * @LastEditTime: 2024-10-30 21:57:32
 * @version:
 */
#include "foundation_layer/file.hpp"
#include "foundation_layer/memory.hpp"

#define MAX_PATH 65536
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Genesis
{
    FileService *FileService::instance()
    {
        static FileService service;
        return &service;
    }

    ////////////basic file operation
    void FileService::fileOpen(const char *path, FileHandle *handle, const char *mode)
    {
        *handle = fopen(path, mode);
    }

    void FileService::fileClose(FileHandle handle)
    {
        if (handle)
            fclose(handle);
    }

    size_t FileService::fileWrite(FileHandle *handle, uint8_t *data, uint32_t size, uint32_t count)
    {
        return fwrite(data, size, count, *handle);
    }

    bool FileService::fileDelete(const char *path)
    {
        return remove(path) == 0;
    }

    bool FileService::fileExists(const char *path)
    {
        return access(path, F_OK) == 0;
    }

    long FileService::fileGetSize(FileHandle *handle)
    {
        if (!handle || !*handle)
            return -1;

        long pos = ftell(*handle);
        if (pos < 0 || fseek(*handle, 0, SEEK_END) != 0)
            return -1;
        long size = ftell(*handle);
        if (fseek(*handle, pos, SEEK_SET) != 0)
            return -1;
        return size;
    }

    ////////////file operation
    FileReadResult FileService::readBin(const char *path, Allocator *allocator)
    {
        FileReadResult result{0, nullptr};
        FileHandle handle = nullptr;
        fileOpen(path, &handle, "rb");
        if (!handle)
            return result;

        long file_size = fileGetSize(&handle);
        if (file_size <= 0)
        {
            fileClose(handle);
            return result;
        }

        result.data = (char *)GenesisAlloc((size_t)file_size, allocator);
        if (result.data)
            result.size = (uint32_t)fread(result.data, 1, (size_t)file_size, handle);
        fileClose(handle);
        if (result.size == 0 && result.data)
        {
            GenesisDealloc(result.data, allocator);
            result.data = nullptr;
        }
        return result;
    }

    char *FileService::readBin(const char *path, Allocator *allocator, uint32_t size)
    {
        FileHandle handle = nullptr;
        fileOpen(path, &handle, "rb");
        if (!handle)
            return nullptr;

        long file_size = fileGetSize(&handle);
        if (file_size < 0 || (uint64_t)file_size < size)
        {
            fileClose(handle);
            return nullptr;
        }

        char *result = (char *)GenesisAlloc((size_t)size + 1, allocator);
        if (result)
        {
            size_t bytes = fread(result, 1, size, handle);
            if (bytes != size)
            {
                GenesisDealloc(result, allocator);
                result = nullptr;
            }
            else
            {
                result[size] = '\0';
            }
        }
        fileClose(handle);
        return result;
    }

    FileReadResult FileService::readText(const char *path, Allocator *allocator)
    {
        FileReadResult result{0, nullptr};
        FileHandle handle = nullptr;
        fileOpen(path, &handle, "r");
        if (!handle)
            return result;

        long file_size = fileGetSize(&handle);
        if (file_size < 0)
        {
            fileClose(handle);
            return result;
        }

        result.data = (char *)GenesisAlloc((size_t)file_size + 1, allocator);
        if (result.data)
        {
            result.size = (uint32_t)fread(result.data, 1, (size_t)file_size, handle);
            result.data[result.size] = '\0';
        }
        fileClose(handle);
        return result;
    }

    char *FileService::readText(const char *path, Allocator *allocator, uint32_t size)
    {
        return readBin(path, allocator, size);
    }
}
