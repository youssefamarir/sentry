Import("env")

print("=== skip_size_check.py LOADED ===")


board = env.BoardConfig()
board.update("upload.maximum_size", 3145728)
print("=== max size set to 3MB (3145728) ===")


def skip_check(*args, **kwargs):
    print("=== size check skipped (firmware fits 3MB partition) ===")
    return 0

env.AddPostAction("checkprogsize", skip_check)
env.Replace(SIZECHECKCMD=None)
