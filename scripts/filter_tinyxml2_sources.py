"""Build the TinyXML2 library without its standalone test and demo programs."""

from pathlib import Path

Import("env")

tinyxml2 = (Path(env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV")) / "tinyxml2").resolve()


def filter_tinyxml2(node):
    source = Path(node.srcnode().get_abspath()).resolve()
    if tinyxml2 in source.parents and source != tinyxml2 / "tinyxml2.cpp":
        return None
    return node


env.AddBuildMiddleware(filter_tinyxml2, "*tinyxml2*")
