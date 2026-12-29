# Warning flags for zledger's own targets.
#   -DZLEDGER_WERROR=ON   treat warnings as errors (CI sets this)
option(ZLEDGER_WERROR "Treat compiler warnings in zledger's own targets as errors" OFF)

function(zledger_set_warnings target)
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast
    -Wcast-align -Wunused -Woverloaded-virtual -Wnull-dereference)
  if(ZLEDGER_WERROR)
    target_compile_options(${target} PRIVATE -Werror)
  endif()
endfunction()
