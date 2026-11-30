#pragma once

#include <stdint.h>

namespace mfqueue {

enum class FileIssue : uint8_t {
  NONE,
  MISSING,
  OPEN_FAILED,
  READ_FAILED,
  JSON_INVALID,
  JSON_NO_MEMORY,
  NON_OBJECT,
  RECORD_TOO_LARGE,
};

enum class Failure : uint8_t {
  NONE,
  PRIMARY_MISSING,
  PRIMARY_OPEN_FAILED,
  PRIMARY_READ_FAILED,
  PRIMARY_JSON_INVALID,
  PRIMARY_JSON_NO_MEMORY,
  PRIMARY_NON_OBJECT,
  PRIMARY_RECORD_TOO_LARGE,
  BACKUP_MISSING,
  BACKUP_INVALID,
  BACKUP_VALIDATION_FAILED,
  BAD_PRESERVE_ALREADY_EXISTS,
  PRIMARY_PRESERVE_RENAME_FAILED,
  BACKUP_RESTORE_RENAME_FAILED,
  BACKUP_RESTORE_INVALID,
  TEMP_RESTORE_INVALID,
  TEMP_MISSING,
  TEMP_VALIDATION_FAILED,
  TEMP_RESTORE_RENAME_FAILED,
  APPEND_SHORT_WRITE,
};

enum class File : uint8_t { NONE, PRIMARY, BACKUP, TEMP, PRESERVED };
enum class RecoveryStep : uint8_t { BACKUP_RESTORE, TEMP_RESTORE };

// Action queue records are JSONL with exactly one LF terminator. Arduino
// Print::println() appends CRLF, so callers must account for each write.
inline bool actionAppendComplete(uint32_t payloadBytes, uint32_t payloadWritten,
                                 uint32_t newlineWritten) {
  return payloadWritten == payloadBytes && newlineWritten == 1U;
}

struct Diagnostic {
  Failure failure = Failure::NONE;
  File file = File::NONE;
  FileIssue fileIssue = FileIssue::NONE;
  uint32_t recordIndex = 0;
  uint32_t fileSize = 0;
  uint32_t expectedBytes = 0;
  uint32_t writtenBytes = 0;
};

inline const char* fileIssueName(FileIssue issue) {
  switch (issue) {
    case FileIssue::NONE: return "NONE";
    case FileIssue::MISSING: return "MISSING";
    case FileIssue::OPEN_FAILED: return "OPEN_FAILED";
    case FileIssue::READ_FAILED: return "READ_FAILED";
    case FileIssue::JSON_INVALID: return "JSON_INVALID";
    case FileIssue::JSON_NO_MEMORY: return "JSON_NO_MEMORY";
    case FileIssue::NON_OBJECT: return "NON_OBJECT";
    case FileIssue::RECORD_TOO_LARGE: return "RECORD_TOO_LARGE";
  }
  return "UNKNOWN";
}

inline const char* failureName(Failure failure) {
  switch (failure) {
    case Failure::NONE: return "NONE";
    case Failure::PRIMARY_MISSING: return "PRIMARY_MISSING";
    case Failure::PRIMARY_OPEN_FAILED: return "PRIMARY_OPEN_FAILED";
    case Failure::PRIMARY_READ_FAILED: return "PRIMARY_READ_FAILED";
    case Failure::PRIMARY_JSON_INVALID: return "PRIMARY_JSON_INVALID";
    case Failure::PRIMARY_JSON_NO_MEMORY: return "PRIMARY_JSON_NO_MEMORY";
    case Failure::PRIMARY_NON_OBJECT: return "PRIMARY_NON_OBJECT";
    case Failure::PRIMARY_RECORD_TOO_LARGE: return "PRIMARY_RECORD_TOO_LARGE";
    case Failure::BACKUP_MISSING: return "BACKUP_MISSING";
    case Failure::BACKUP_INVALID: return "BACKUP_INVALID";
    case Failure::BACKUP_VALIDATION_FAILED: return "BACKUP_VALIDATION_FAILED";
    case Failure::BAD_PRESERVE_ALREADY_EXISTS: return "BAD_PRESERVE_ALREADY_EXISTS";
    case Failure::PRIMARY_PRESERVE_RENAME_FAILED: return "PRIMARY_PRESERVE_RENAME_FAILED";
    case Failure::BACKUP_RESTORE_RENAME_FAILED: return "BACKUP_RESTORE_RENAME_FAILED";
    case Failure::BACKUP_RESTORE_INVALID: return "BACKUP_RESTORE_INVALID";
    case Failure::TEMP_RESTORE_INVALID: return "TEMP_RESTORE_INVALID";
    case Failure::TEMP_MISSING: return "TEMP_MISSING";
    case Failure::TEMP_VALIDATION_FAILED: return "TEMP_VALIDATION_FAILED";
    case Failure::TEMP_RESTORE_RENAME_FAILED: return "TEMP_RESTORE_RENAME_FAILED";
    case Failure::APPEND_SHORT_WRITE: return "APPEND_SHORT_WRITE";
  }
  return "UNKNOWN";
}

inline const char* fileName(File file) {
  switch (file) {
    case File::NONE: return "NONE";
    case File::PRIMARY: return "PRIMARY";
    case File::BACKUP: return "BACKUP";
    case File::TEMP: return "TEMP";
    case File::PRESERVED: return "PRESERVED";
  }
  return "UNKNOWN";
}

inline Failure failureForPrimaryIssue(FileIssue issue) {
  switch (issue) {
    case FileIssue::MISSING: return Failure::PRIMARY_MISSING;
    case FileIssue::OPEN_FAILED: return Failure::PRIMARY_OPEN_FAILED;
    case FileIssue::READ_FAILED: return Failure::PRIMARY_READ_FAILED;
    case FileIssue::JSON_INVALID: return Failure::PRIMARY_JSON_INVALID;
    case FileIssue::JSON_NO_MEMORY: return Failure::PRIMARY_JSON_NO_MEMORY;
    case FileIssue::NON_OBJECT: return Failure::PRIMARY_NON_OBJECT;
    case FileIssue::RECORD_TOO_LARGE: return Failure::PRIMARY_RECORD_TOO_LARGE;
    case FileIssue::NONE: break;
  }
  return Failure::NONE;
}

inline Failure failureForPrimaryPreserve(bool renameSucceeded) {
  return renameSucceeded ? Failure::NONE : Failure::PRIMARY_PRESERVE_RENAME_FAILED;
}

inline Failure failureForBlockedPrimaryRecovery(bool backupExists,
                                                FileIssue backupIssue,
                                                bool preservedPathOccupied) {
  if (!backupExists || backupIssue == FileIssue::MISSING) return Failure::BACKUP_MISSING;
  if (backupIssue == FileIssue::OPEN_FAILED || backupIssue == FileIssue::READ_FAILED ||
      backupIssue == FileIssue::JSON_NO_MEMORY) return Failure::BACKUP_VALIDATION_FAILED;
  if (backupIssue != FileIssue::NONE) return Failure::BACKUP_INVALID;
  if (preservedPathOccupied) return Failure::BAD_PRESERVE_ALREADY_EXISTS;
  return Failure::NONE;
}

inline Failure failureForRestore(RecoveryStep step, FileIssue issue, bool renameSucceeded) {
  if (step == RecoveryStep::BACKUP_RESTORE) {
    if (issue == FileIssue::MISSING) return Failure::BACKUP_MISSING;
    if (issue == FileIssue::OPEN_FAILED || issue == FileIssue::READ_FAILED ||
        issue == FileIssue::JSON_NO_MEMORY) return Failure::BACKUP_VALIDATION_FAILED;
    if (issue != FileIssue::NONE) return Failure::BACKUP_RESTORE_INVALID;
    return renameSucceeded ? Failure::NONE : Failure::BACKUP_RESTORE_RENAME_FAILED;
  }
  if (issue == FileIssue::MISSING) return Failure::TEMP_MISSING;
  if (issue == FileIssue::OPEN_FAILED || issue == FileIssue::READ_FAILED ||
      issue == FileIssue::JSON_NO_MEMORY) return Failure::TEMP_VALIDATION_FAILED;
  if (issue != FileIssue::NONE) return Failure::TEMP_RESTORE_INVALID;
  return renameSucceeded ? Failure::NONE : Failure::TEMP_RESTORE_RENAME_FAILED;
}

}  // namespace mfqueue
