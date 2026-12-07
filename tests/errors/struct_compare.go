// ERROR 10: comparison of struct values is not supported
package main

import "fmt"

type P struct{ x int }

func main() {
	var a, b P
	fmt.Println(a == b)
}
