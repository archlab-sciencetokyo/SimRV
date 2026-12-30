if(NOT DEFINED ACT_RUNNER OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "ACT_RUNNER and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")
file(WRITE "${WORK_DIR}/sample.elf" "")
file(WRITE "${WORK_DIR}/fake-simrv" "#!/bin/sh\nprintf '%s\\n' \"$@\" > '${WORK_DIR}/args'\nprintf 'ISA TEST PASS\\n'\nexec 1>&- 2>&-\nsleep 0.05\nexit 7\n")
file(CHMOD "${WORK_DIR}/fake-simrv" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

execute_process(
  COMMAND "${ACT_RUNNER}" --simrv "${WORK_DIR}/fake-simrv"
          --elf-dir "${WORK_DIR}/sample.elf" --mode cycle-accurate --jobs 1
          --report "${WORK_DIR}/report.json"
  RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 10)
if(NOT result EQUAL 1)
  message(FATAL_ERROR "ACT runner accepted a failing child: ${result}\n${output}\n${error}")
endif()
file(READ "${WORK_DIR}/args" args)
file(READ "${WORK_DIR}/report.json" report)
if(NOT args MATCHES "--mode\ncycle-accurate\n" OR
   NOT report MATCHES "\"mode\": \"cycle-accurate\"" OR
   NOT report MATCHES "\"status\": \"FAIL\"")
  message(FATAL_ERROR "ACT runner did not preserve cycle mode and failure in its report")
endif()

execute_process(COMMAND "${ACT_RUNNER}" --mode unsupported --elf-dir "${WORK_DIR}/sample.elf"
                RESULT_VARIABLE invalid OUTPUT_QUIET ERROR_QUIET)
if(NOT invalid EQUAL 2)
  message(FATAL_ERROR "ACT runner accepted an unsupported execution mode: ${invalid}")
endif()
