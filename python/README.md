# elk for Python

`ctypes` bindings for the [elk](../README.md) device simulator and test toolkit. Standard library only,
Python 3.9 or newer, on Linux, macOS, FreeBSD and Windows. See [docs/user/library/library-start.md](../docs/user/library/library-start.md).

```bash
make python              # builds libelk.so and copies it into python/elk/
pip install ./python
```

```python
import elk

with elk.serve(config="profiles/minimal.scm", port=0) as srv:
    print(srv.port, srv.device(1).read("holding", 0, 1))
```

`serve()` needs a config. It uses the config's first `(endpoint ...)` section, or, in a config without one, an endpoint with id `"default"` on TCP 1502 that serves every device; only the keyword arguments you pass override it, and `port=0` picks a free port. With `Context.serve()` you pass the endpoint `id` yourself and assign devices to it with `Device.add_endpoint()`.

Without the copied library, set `ELK_LIB=/path/to/libelk.so`.
Run the tests with `make python-tests`.
