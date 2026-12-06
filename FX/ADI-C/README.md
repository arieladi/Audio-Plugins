# ADI-C

The Clean compressor, Opto gain envelope, sidechain filters, key EQ and their component tests come from ADI DAW commit `b93e940e84d934a4505823370d01a101363d1d8c`. The source directories were `adi_daw/src/adi/mix/{compressor,opto,clean_key,key_eq,filters}`. The test sources were the corresponding `adi_daw/tests/test_mix_*.cpp` files.

Configure this directory with CMake and enable `BUILD_TESTING` to run the component tests with CTest.
