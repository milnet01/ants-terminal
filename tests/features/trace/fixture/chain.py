def leaf(n):
    if n:
        mid(n - 1)


def mid(n):
    leaf(n)
    leaf(n + 1)
    unknownHelper(n)


def top():
    mid(3)
