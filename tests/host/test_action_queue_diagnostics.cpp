#include "mesflow_action_queue_diagnostics.h"
#include <cassert>
#include <cstring>

int main() {
  using namespace mfqueue;
  assert(failureForPrimaryIssue(FileIssue::OPEN_FAILED) == Failure::PRIMARY_OPEN_FAILED);
  assert(failureForPrimaryIssue(FileIssue::READ_FAILED) == Failure::PRIMARY_READ_FAILED);
  assert(failureForPrimaryIssue(FileIssue::JSON_INVALID) == Failure::PRIMARY_JSON_INVALID);
  assert(failureForPrimaryIssue(FileIssue::JSON_NO_MEMORY) == Failure::PRIMARY_JSON_NO_MEMORY);
  assert(failureForPrimaryIssue(FileIssue::NON_OBJECT) == Failure::PRIMARY_NON_OBJECT);
  assert(failureForPrimaryIssue(FileIssue::RECORD_TOO_LARGE) == Failure::PRIMARY_RECORD_TOO_LARGE);
  assert(failureForPrimaryPreserve(false) == Failure::PRIMARY_PRESERVE_RENAME_FAILED);
  assert(failureForPrimaryPreserve(true) == Failure::NONE);

  // String::println() appends CRLF; the JSONL append contract is exactly one LF.
  assert(actionAppendComplete(20, 20, 1));
  assert(!actionAppendComplete(20, 20, 0));
  assert(!actionAppendComplete(20, 19, 1));
  assert(!actionAppendComplete(20, 20, 2));

  assert(failureForBlockedPrimaryRecovery(false, FileIssue::NONE, false) == Failure::BACKUP_MISSING);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::MISSING, false) == Failure::BACKUP_MISSING);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::JSON_INVALID, false) == Failure::BACKUP_INVALID);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::OPEN_FAILED, false) == Failure::BACKUP_VALIDATION_FAILED);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::READ_FAILED, false) == Failure::BACKUP_VALIDATION_FAILED);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::JSON_NO_MEMORY, false) == Failure::BACKUP_VALIDATION_FAILED);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::NONE, true) == Failure::BAD_PRESERVE_ALREADY_EXISTS);
  assert(failureForBlockedPrimaryRecovery(true, FileIssue::NONE, false) == Failure::NONE);

  assert(failureForRestore(RecoveryStep::BACKUP_RESTORE, FileIssue::JSON_INVALID, false) == Failure::BACKUP_RESTORE_INVALID);
  assert(failureForRestore(RecoveryStep::BACKUP_RESTORE, FileIssue::MISSING, false) == Failure::BACKUP_MISSING);
  assert(failureForRestore(RecoveryStep::BACKUP_RESTORE, FileIssue::OPEN_FAILED, false) == Failure::BACKUP_VALIDATION_FAILED);
  assert(failureForRestore(RecoveryStep::BACKUP_RESTORE, FileIssue::NONE, false) == Failure::BACKUP_RESTORE_RENAME_FAILED);
  assert(failureForRestore(RecoveryStep::BACKUP_RESTORE, FileIssue::NONE, true) == Failure::NONE);
  assert(failureForRestore(RecoveryStep::TEMP_RESTORE, FileIssue::NON_OBJECT, false) == Failure::TEMP_RESTORE_INVALID);
  assert(failureForRestore(RecoveryStep::TEMP_RESTORE, FileIssue::MISSING, false) == Failure::TEMP_MISSING);
  assert(failureForRestore(RecoveryStep::TEMP_RESTORE, FileIssue::JSON_NO_MEMORY, false) == Failure::TEMP_VALIDATION_FAILED);
  assert(failureForRestore(RecoveryStep::TEMP_RESTORE, FileIssue::NONE, false) == Failure::TEMP_RESTORE_RENAME_FAILED);
  assert(failureForRestore(RecoveryStep::TEMP_RESTORE, FileIssue::NONE, true) == Failure::NONE);

  assert(std::strcmp(failureName(Failure::APPEND_SHORT_WRITE), "APPEND_SHORT_WRITE") == 0);
  assert(std::strcmp(fileName(File::PRIMARY), "PRIMARY") == 0);
  assert(std::strcmp(fileIssueName(FileIssue::JSON_NO_MEMORY), "JSON_NO_MEMORY") == 0);
  Diagnostic clean;
  assert(clean.failure == Failure::NONE && clean.file == File::NONE && clean.recordIndex == 0);
}
