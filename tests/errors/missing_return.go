// ERROR 4: missing return
package main

func f(x int) int {
	if x > 0 {
		return 1
	}
}

func main() {
	f(1)
}
