# The Android profile has room for the original allocator's virtual pools.
# The opening fault occurs with the host allocator. The invalid state pointer's writer is open.
NATIVE_UE_MALLOC = {
    'd6c415c3d1ff71490b10784f46ec5c2a': ('android',),
}

BINDING = [
    {
        'what': 'Run the original Unreal allocator on Android',
        'now': 'build',
        'goal': 'host',
        'purpose': 'runtime',
        'why': 'the Android profile can reserve the native allocator pools',
        'blocked': 'the writer of the invalid graphics-state pointer is unknown',
        'checked': 'v262144 ran at Iwatodai Station on Qualcomm and Turnip with an offline shader library',
    },
]
