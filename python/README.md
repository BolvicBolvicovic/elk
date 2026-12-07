# elk for Python

`ctypes` bindings for the [elk](../README.md) Modbus device simulator. Standard library only,
Python 3.9 or newer, Linux only. See [docs/user/python/python-start.md](../docs/user/python/python-start.md).

```bash
make python              # builds libelk.so and copies it into python/elk/
pip install ./python
```

```python
import elk

with elk.serve(config="profiles/minimal.scm", port=0) as srv:
    print(srv.port, srv.device(1).read("holding", 0, 1))
```

With a config, `serve()` uses what the binary would (its `(endpoint ...)` section, or TCP 1502 without one) and only the keyword arguments you pass override it; `port=0` picks a free port, and without a config you get TCP on a free port.

Without the copied library, set `ELK_LIB=/path/to/libelk.so`.
Run the tests with `make python-tests`.
