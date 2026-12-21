// The assertion the playground tests share: prints `ok`/`FAIL` and exits at the first failure.

export function check(ok, what) {
	console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
	if (!ok) process.exit(1);
}
