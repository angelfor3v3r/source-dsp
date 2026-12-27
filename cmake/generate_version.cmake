# Writes the version header. This runs on every build with `cmake -P`, so new commits and tags show up without configuring again.
# Needs `SOURCE_DIR`, `INPUT`, `OUTPUT` and `REPOSITORY_URL`. Without `GIT_EXECUTABLE` or a repository, the commit is `unknown`.
#
# The version comes from a `v1.2.3` tag on the current commit. Without one, or with changes that aren't committed, it's `dev`.
cmake_minimum_required(VERSION 3.30)

foreach (variable IN ITEMS SOURCE_DIR INPUT OUTPUT REPOSITORY_URL)
    if (NOT DEFINED ${variable})
        message(FATAL_ERROR "`${variable}` isn't set.")
    endif ()
endforeach ()

set(VERSION_NUMBER "0.0.0")
set(VERSION_NAME "dev")
set(COMMIT_HASH "unknown")

# Sets `output` to what git prints, or to nothing if it fails.
function(run_git output)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" --no-optional-locks ${ARGN}
        WORKING_DIRECTORY "${SOURCE_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE text
        ERROR_VARIABLE error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)

    if (NOT result EQUAL 0)
        set(text "")

        # Git refuses to read folders that belong to someone else, which can happen in CI.
        if (NOT error STREQUAL "")
            message(WARNING "Couldn't read the version from git. ${error}")
        endif ()
    endif ()

    set(${output} "${text}" PARENT_SCOPE)
endfunction()

# Without the check, git would use a repository that this folder happens to be inside of.
if (GIT_EXECUTABLE AND EXISTS "${SOURCE_DIR}/.git")
    # This prints nothing in a repository without commits.
    run_git(hash rev-parse --verify --quiet --short=7 HEAD)
    if (NOT hash STREQUAL "")
        set(COMMIT_HASH "${hash}")
        run_git(changes status --porcelain --untracked-files=no)
        run_git(tags tag --points-at HEAD)
        string(REPLACE "\n" ";" tags "${tags}")
        list(FILTER tags INCLUDE REGEX "^v(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$")
        list(SORT tags COMPARE NATURAL ORDER DESCENDING)
        if (changes STREQUAL "" AND NOT tags STREQUAL "")
            list(GET tags 0 VERSION_NAME)
            string(SUBSTRING "${VERSION_NAME}" 1 -1 VERSION_NUMBER)
        endif ()
    endif ()
endif ()

# This leaves the file alone when nothing changed, so the code that includes it isn't built again.
configure_file("${INPUT}" "${OUTPUT}" @ONLY)
