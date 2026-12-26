"""A stand-in for Blender's bpy, for dry_run.py only: every name in it exists and does nothing."""

import types


class _Anything(types.ModuleType):

    def __getattr__(s, n):
        if n.startswith('__'):
            raise AttributeError(n)
        return _Anything(n)

    def __call__(s, *a, **k):
        return _Anything('x')

import sys
_module = _Anything('bpy')
sys.modules['bpy'] = _module
