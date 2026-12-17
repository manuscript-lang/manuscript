# Passive Linux runner facts. Missing files are reported, never a reason to fail a build.
cmake_host_system_information(RESULT cpu QUERY PROCESSOR_DESCRIPTION)
cmake_host_system_information(RESULT cores QUERY NUMBER_OF_LOGICAL_CORES)
message(STATUS "CI runner CPU: ${cpu}; logical processors: ${cores}")
foreach(path IN ITEMS
    /proc/self/cgroup
    /sys/fs/cgroup/cpu.max
    /sys/fs/cgroup/cpu.stat
    /sys/fs/cgroup/cpuset.cpus.effective
    /sys/fs/cgroup/cpu/cpu.cfs_quota_us
    /sys/fs/cgroup/cpu/cpu.cfs_period_us
    /sys/fs/cgroup/cpu/cpu.stat)
  if(EXISTS "${path}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E cat "${path}"
      RESULT_VARIABLE status OUTPUT_VARIABLE value ERROR_QUIET TIMEOUT 1)
    if(status STREQUAL "0")
      string(SUBSTRING "${value}" 0 4096 value)
      string(STRIP "${value}" value)
      message(STATUS "CI runner ${path}:\n${value}")
    else()
      message(STATUS "CI runner ${path}: unreadable")
    endif()
  else()
    message(STATUS "CI runner ${path}: unavailable")
  endif()
endforeach()
